/* A virtio-gpu for one UML guest, drawn by the phone's GPU:
 * gpu_device LIBRARY SOCKET [SCREEN READY [BUFFER_SOCKET]]
 *
 * UML connects to SOCKET and speaks vhost-user: it passes a descriptor for the
 * guest's memory, so commands and pictures are read there without copying them
 * through the socket. Every guest address is checked before use.
 *
 * With the app's shared screen and its frame eventfd, inherited as descriptors, the
 * guest also gets a monitor. Android does without one and only uses a render node. */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/virtio_config.h>
#include <linux/virtio_gpu.h>
#include <linux/virtio_ring.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include "uml_mailbox.h"
#include "virgl.h"
#include "scanout.h"

/* Guest apps choose the command size, and it arrives in 4 KiB pieces. */
enum { QUEUES = 2, MAX_RING = 1024, MAX_COMMAND = 16 << 20, MAX_PARTS = MAX_COMMAND / 4096 + 8 };

enum { GET_FEATURES = 1, SET_FEATURES, SET_OWNER, SET_MEM_TABLE = 5, SET_VRING_NUM = 8,
       SET_VRING_ADDR, SET_VRING_BASE, GET_VRING_BASE, SET_VRING_KICK, SET_VRING_CALL,
       SET_VRING_ERR, GET_PROTOCOL_FEATURES, SET_PROTOCOL_FEATURES, GET_QUEUE_NUM,
       SET_VRING_ENABLE, GET_CONFIG = 24, SET_CONFIG };
enum { MESSAGE_VERSION = 1, MESSAGE_REPLY = 4, MESSAGE_NEED_REPLY = 8 };

#define FEATURES (1ull << VIRTIO_F_VERSION_1 | 1ull << VIRTIO_RING_F_INDIRECT_DESC | \
                  1ull << 30 /* vhost-user protocol features */ | 1ull << VIRTIO_GPU_F_VIRGL)
#define PROTOCOL_FEATURES (1ull << 3 /* acknowledgements */ | 1ull << 9 /* config space */)

struct __attribute__((packed)) message {
    uint32_t request, flags, size;
    union {
        uint64_t number;
        struct { uint32_t index, value; } state;
        struct { uint32_t index, flags; uint64_t desc, used, avail, log; } ring;
        struct {
            uint32_t count, padding;
            struct { uint64_t guest, size, user, offset; } region[2];
        } memory;
        struct { uint32_t offset, size, flags; uint8_t data[256]; } config;
    };
};
enum { HEADER = 12 };

struct queue {
    uint32_t size;
    uint16_t next;
    bool enabled;
    int kick, call;
    struct vring_desc *desc;
    struct vring_avail *avail;
    struct vring_used *used;
};

/* A command split over guest buffers: what the guest sent, then room for the reply. */
struct request {
    struct queue *queue;
    uint16_t head;
    struct iovec in[MAX_PARTS], out[MAX_PARTS];
    int in_count, out_count;
    bool too_long;
};

struct waiting {
    struct waiting *next;
    uint32_t fence;
    struct queue *queue;
    uint16_t head;
    uint32_t length;
};

static struct { uint64_t guest, size; uint8_t *host; } regions[2];
static struct queue queues[QUEUES];
static struct waiting *waiting, **waiting_end = &waiting;
static uint32_t last_fence;

/* The monitor. */
static uint8_t *screen;
static uint32_t width = UML_DEFAULT_WIDTH, height = UML_DEFAULT_HEIGHT;
static int ready = -1;
static GLuint slots[3];
static uint32_t shown; /* the resource that the guest chose to show */
static struct virtio_gpu_rect view;

static __attribute__((noreturn, format(printf, 1, 2))) void stop(const char *format, ...) {
    va_list args;
    va_start(args, format);
    printf("FAIL: ");
    vprintf(format, args);
    printf("\n");
    exit(1);
}

static void *guest(uint64_t address, uint64_t length) {
    for (int i = 0; i < 2; ++i)
        if (regions[i].host && address >= regions[i].guest &&
            address - regions[i].guest <= regions[i].size &&
            length <= regions[i].size - (address - regions[i].guest))
            return regions[i].host + (address - regions[i].guest);
    return NULL;
}

/* Copies between a flat buffer and scattered guest memory. Returns the bytes copied. */
static size_t gather(void *to, const struct iovec *from, int count, size_t skip, size_t length) {
    size_t done = 0;
    for (int i = 0; i < count && done < length; ++i) {
        if (skip >= from[i].iov_len) {
            skip -= from[i].iov_len;
            continue;
        }
        size_t part = from[i].iov_len - skip;
        if (part > length - done) part = length - done;
        memcpy((char *)to + done, (char *)from[i].iov_base + skip, part);
        done += part;
        skip = 0;
    }
    return done;
}

static size_t scatter(const struct iovec *to, int count, const void *from, size_t length) {
    size_t done = 0;
    for (int i = 0; i < count && done < length; ++i) {
        size_t part = to[i].iov_len < length - done ? to[i].iov_len : length - done;
        memcpy(to[i].iov_base, (const char *)from + done, part);
        done += part;
    }
    return done;
}

static size_t total(const struct iovec *parts, int count) {
    size_t size = 0;
    for (int i = 0; i < count; ++i) size += parts[i].iov_len;
    return size;
}

static void complete(struct queue *queue, uint16_t head, uint32_t length) {
    /* A fence can finish after the guest has turned the queue off. */
    if (!queue->enabled) return;
    uint16_t index = queue->used->idx;
    queue->used->ring[index % queue->size] = (struct vring_used_elem){head, length};
    __atomic_store_n(&queue->used->idx, index + 1, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint64_t one = 1;
    if (queue->call >= 0 && !(__atomic_load_n(&queue->avail->flags, __ATOMIC_RELAXED) &
                              VRING_AVAIL_F_NO_INTERRUPT))
        while (write(queue->call, &one, sizeof(one)) < 0 && errno == EINTR) {}
}

/* Fences finish in order, so this one also covers all earlier ones. */
static void on_fence(void *cookie, uint32_t fence) {
    (void)cookie;
    while (waiting && (int32_t)(fence - waiting->fence) >= 0) {
        struct waiting *done = waiting;
        waiting = done->next;
        if (!waiting) waiting_end = &waiting;
        complete(done->queue, done->head, done->length);
        free(done);
    }
}

static int add_part(struct request *request, struct vring_desc desc) {
    void *host = guest(desc.addr, desc.len);
    bool out = desc.flags & VRING_DESC_F_WRITE;
    int *count = out ? &request->out_count : &request->in_count;
    if (!host || (!out && request->out_count)) return -1;
    if (*count == MAX_PARTS) {
        request->too_long = true;
        return 0;
    }
    (out ? request->out : request->in)[(*count)++] = (struct iovec){host, desc.len};
    return 0;
}

/* Collects the buffers of one command. The guest can change them, so copy each entry once. */
static int collect(struct request *request) {
    struct vring_desc *table = request->queue->desc;
    uint32_t size = request->queue->size, index = request->head;
    request->in_count = request->out_count = 0;
    request->too_long = false;
    if (index >= size) return -1;
    struct vring_desc desc = table[index];
    if (desc.flags & VRING_DESC_F_INDIRECT) {
        table = guest(desc.addr, desc.len);
        size = desc.len / sizeof(desc);
        if (!table || !size) return -1;
        desc = table[0];
    }
    for (uint32_t steps = 0; steps < size; ++steps) {
        if ((desc.flags & VRING_DESC_F_INDIRECT) || add_part(request, desc)) return -1;
        if (!(desc.flags & VRING_DESC_F_NEXT)) return 0;
        if (desc.next >= size) return -1;
        desc = table[desc.next];
    }
    return -1;
}

static void detach(uint32_t resource) {
    struct iovec *parts = NULL;
    int count = 0;
    virgl.resource_detach_iov(resource, &parts, &count);
    free(parts);
}

static uint32_t attach(struct request *request,
                       struct virtio_gpu_resource_attach_backing *command) {
    uint32_t count = command->nr_entries;
    size_t bytes = (size_t)count * sizeof(struct virtio_gpu_mem_entry);
    if (!count || count > 1 << 20 ||
        total(request->in, request->in_count) < sizeof(*command) + bytes)
        return VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
    struct virtio_gpu_mem_entry *entries = malloc(bytes);
    struct iovec *parts = calloc(count, sizeof(*parts));
    uint32_t result = VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY;
    if (entries && parts) {
        gather(entries, request->in, request->in_count, sizeof(*command), bytes);
        result = VIRTIO_GPU_RESP_OK_NODATA;
        for (uint32_t i = 0; i < count; ++i) {
            parts[i] = (struct iovec){guest(entries[i].addr, entries[i].length), entries[i].length};
            if (!parts[i].iov_base) result = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
        }
        if (result == VIRTIO_GPU_RESP_OK_NODATA &&
            virgl.resource_attach_iov(command->resource_id, parts, count))
            result = VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID;
    }
    free(entries);
    if (result != VIRTIO_GPU_RESP_OK_NODATA) free(parts);
    return result;
}

static uint32_t submit(struct request *request, struct virtio_gpu_cmd_submit *command) {
    static uint32_t *buffer;
    static uint32_t room;
    if (command->size % 4 || command->size > MAX_COMMAND)
        return VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
    if (command->size > room) {
        free(buffer);
        buffer = malloc(command->size);
        room = buffer ? command->size : 0;
        if (!buffer) return VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY;
    }
    /* Copy first: the guest must not change commands after they are checked. */
    if (gather(buffer, request->in, request->in_count, sizeof(*command), command->size) !=
        command->size) return VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
    return virgl.submit_cmd(buffer, command->hdr.ctx_id, command->size / 4)
        ? VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER : VIRTIO_GPU_RESP_OK_NODATA;
}

/* Publish the same slot number for either a hardware buffer or a CPU frame. */
static uint32_t show(void) {
    static unsigned back = UML_BACK;
    struct uml_mailbox *box = (void *)screen;
    size_t bytes = width * height * 4;
    uint32_t *frame = (void *)(screen + UML_HEADER + back * bytes);
    unsigned old;
    box->hardware[back] = 0;
    if (shown) {
        struct virgl_renderer_resource_info info;
        if (virgl.resource_get_info(shown, &info)) return VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID;
        if (slots[back] && !__atomic_load_n(&box->disable_hardware, __ATOMIC_ACQUIRE) &&
            info.tex_id && !view.x && !view.y && info.width == width && info.height == height &&
            (info.virgl_format == VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM ||
             info.virgl_format == VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM ||
             info.virgl_format == VIRTIO_GPU_FORMAT_R8G8B8A8_UNORM ||
             info.virgl_format == VIRTIO_GPU_FORMAT_R8G8B8X8_UNORM)) {
            if (copy_texture(info.tex_id, slots[back], 0, 0, width, height,
                             info.flags & VIRTIO_GPU_RESOURCE_FLAG_Y_0_TOP)) {
                box->hardware[back] = 1;
                goto publish;
            }
            printf("Shared GPU blit failed; using CPU readback\n");
            __atomic_store_n(&box->disable_hardware, 1, __ATOMIC_RELEASE);
        }
        bool swap = info.virgl_format == VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM ||
                    info.virgl_format == VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
        struct virgl_box area = {view.x, view.y, 0, width, height, 1};
        struct iovec to = {frame, bytes};
        if (virgl.transfer_read_iov(shown, 0, 0, width * 4, 0, &area, 0, &to, 1))
            return VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
        for (unsigned i = 0; i < width * height; ++i) {
            uint32_t p = frame[i];
            if (swap) p = (p & 0xff00) | (p & 0xff) << 16 | (p >> 16 & 0xff);
            frame[i] = p | 0xff000000;
        }
    } else {
        memset(frame, 0, bytes);
    }
publish:
    old = __atomic_exchange_n(&box->middle, back | UML_DIRTY, __ATOMIC_ACQ_REL);
    back = (old & ~UML_DIRTY) < 3 ? old & ~UML_DIRTY : UML_BACK;
    if (!(old & UML_DIRTY)) while (eventfd_write(ready, 1) && errno == EINTR) {}
    return VIRTIO_GPU_RESP_OK_NODATA;
}

/* Describes a monitor with a single size. Without this, Linux offers many that cannot be shown. */
static void describe(struct virtio_gpu_resp_edid *reply) {
    enum { ACROSS = 160, DOWN = 30 };
    unsigned clock = (width + ACROSS) * (height + DOWN) * 60 / 10000;
    static const uint8_t start[] = {
        0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0,
        0x55, 0xac, 1, 0, 0, 0, 0, 0, 0, 36, /* made by "UML", product 1, 2026 */
        1, 4, 0xa0, 0, 0, 120, 0x06, /* EDID 1.4, digital, no physical size, sRGB, preferred size */
        0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54, /* sRGB colours */
        0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, /* no other sizes */
    };
    const uint8_t timing[18] = {
        clock & 255, clock >> 8,
        width & 255, ACROSS, width >> 8 << 4,
        height & 255, DOWN, height >> 8 << 4,
        48, 32, 3 << 4 | 10, 0, 0, 0, 0, 0, 0, 0x1a,
    };
    uint8_t *edid = reply->edid, sum = 0;
    memcpy(edid, start, sizeof(start));
    memcpy(edid + 54, timing, sizeof(timing));
    memcpy(edid + 72, "\0\0\0\xfc\0UML\n         ", 18); /* its name */
    edid[93] = edid[111] = 0x10; /* two unused entries */
    for (int i = 0; i < 127; ++i) sum += edid[i];
    edid[127] = -sum;
    reply->size = 128;
}

static uint32_t set_scanout(const struct virtio_gpu_set_scanout *command) {
    struct virgl_renderer_resource_info info;
    if (command->scanout_id) return VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID;
    if (command->resource_id) {
        if (virgl.resource_get_info(command->resource_id, &info))
            return VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID;
        if (command->r.width != width || command->r.height != height ||
            command->r.x > info.width || info.width - command->r.x < width ||
            command->r.y > info.height || info.height - command->r.y < height)
            return VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
    }
    shown = command->resource_id;
    view = command->r;
    return shown ? VIRTIO_GPU_RESP_OK_NODATA : show();
}

static void handle(struct request *request) {
    static union {
        struct virtio_gpu_ctrl_hdr hdr;
        struct virtio_gpu_resource_unref unref;
        struct virtio_gpu_resource_create_2d create_2d;
        struct virtio_gpu_resource_create_3d create_3d;
        struct virtio_gpu_resource_attach_backing attach;
        struct virtio_gpu_transfer_host_3d transfer;
        struct virtio_gpu_ctx_create context;
        struct virtio_gpu_ctx_resource resource;
        struct virtio_gpu_cmd_submit submit;
        struct virtio_gpu_get_capset_info capset_info;
        struct virtio_gpu_get_capset capset;
        struct virtio_gpu_set_scanout scanout;
        struct virtio_gpu_resource_flush flush;
        struct virtio_gpu_transfer_to_host_2d transfer_2d;
    } command;
    static union {
        struct virtio_gpu_ctrl_hdr hdr;
        struct virtio_gpu_resp_capset_info capset_info;
        struct virtio_gpu_resp_display_info display;
        struct virtio_gpu_resp_edid edid;
        uint8_t bytes[4096];
    } reply;
    size_t length = sizeof(reply.hdr);
    memset(&command, 0, sizeof(command));
    memset(&reply, 0, sizeof(reply));
    uint32_t result = VIRTIO_GPU_RESP_OK_NODATA;
    if (gather(&command, request->in, request->in_count, 0, sizeof(command)) < sizeof(command.hdr))
        result = VIRTIO_GPU_RESP_ERR_UNSPEC;
    if (request->too_long) result = VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY;
    uint32_t context = command.hdr.ctx_id;
    /* Some commands, such as creating a context, leave another program's OpenGL state
     * current without virglrenderer noticing. Only drawing commands reliably don't. */
    static bool drawing;
    if (!drawing || command.hdr.type != VIRTIO_GPU_CMD_SUBMIT_3D) virgl.force_ctx_0();
    drawing = command.hdr.type == VIRTIO_GPU_CMD_SUBMIT_3D;
    if (result == VIRTIO_GPU_RESP_OK_NODATA) switch (command.hdr.type) {
    case VIRTIO_GPU_CMD_GET_CAPSET_INFO:
        reply.capset_info.capset_id = command.capset_info.capset_index ? VIRTIO_GPU_CAPSET_VIRGL2
                                                                       : VIRTIO_GPU_CAPSET_VIRGL;
        virgl.get_cap_set(reply.capset_info.capset_id, &reply.capset_info.capset_max_version,
                          &reply.capset_info.capset_max_size);
        length = sizeof(reply.capset_info);
        result = VIRTIO_GPU_RESP_OK_CAPSET_INFO;
        break;
    case VIRTIO_GPU_CMD_GET_CAPSET: {
        uint32_t version = 0, size = 0;
        virgl.get_cap_set(command.capset.capset_id, &version, &size);
        if (!size || command.capset.capset_version > version ||
            size > sizeof(reply) - sizeof(reply.hdr)) {
            result = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
            break;
        }
        virgl.fill_caps(command.capset.capset_id, command.capset.capset_version,
                        reply.bytes + sizeof(reply.hdr));
        length = sizeof(reply.hdr) + size;
        result = VIRTIO_GPU_RESP_OK_CAPSET;
        break;
    }
    case VIRTIO_GPU_CMD_CTX_CREATE:
        command.context.debug_name[sizeof(command.context.debug_name) - 1] = 0;
        if (!context || virgl.context_create(context, strlen(command.context.debug_name),
                                             command.context.debug_name))
            result = VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID;
        break;
    case VIRTIO_GPU_CMD_CTX_DESTROY:
        virgl.context_destroy(context);
        break;
    case VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE:
        virgl.ctx_attach_resource(context, command.resource.resource_id);
        break;
    case VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE:
        virgl.ctx_detach_resource(context, command.resource.resource_id);
        break;
    case VIRTIO_GPU_CMD_RESOURCE_CREATE_2D:
    case VIRTIO_GPU_CMD_RESOURCE_CREATE_3D: {
        struct virgl_renderer_resource_create_args args = {
            .handle = command.create_3d.resource_id, .target = command.create_3d.target,
            .format = command.create_3d.format, .bind = command.create_3d.bind,
            .width = command.create_3d.width, .height = command.create_3d.height,
            .depth = command.create_3d.depth, .array_size = command.create_3d.array_size,
            .last_level = command.create_3d.last_level, .nr_samples = command.create_3d.nr_samples,
            .flags = command.create_3d.flags};
        if (command.hdr.type == VIRTIO_GPU_CMD_RESOURCE_CREATE_2D)
            args = (struct virgl_renderer_resource_create_args){
                .handle = command.create_2d.resource_id, .target = 2,
                .format = command.create_2d.format, .bind = VIRGL_RES_BIND_RENDER_TARGET,
                .width = command.create_2d.width, .height = command.create_2d.height,
                .depth = 1, .array_size = 1, .flags = VIRTIO_GPU_RESOURCE_FLAG_Y_0_TOP};
        if (!args.handle || virgl.resource_create(&args, NULL, 0))
            result = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
        break;
    }
    case VIRTIO_GPU_CMD_GET_DISPLAY_INFO:
        reply.display.pmodes[0].r = (struct virtio_gpu_rect){0, 0, width, height};
        reply.display.pmodes[0].enabled = screen != NULL;
        length = sizeof(reply.display);
        result = VIRTIO_GPU_RESP_OK_DISPLAY_INFO;
        break;
    case VIRTIO_GPU_CMD_GET_EDID:
        if (!screen) {
            result = VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID;
            break;
        }
        describe(&reply.edid);
        length = sizeof(reply.edid);
        result = VIRTIO_GPU_RESP_OK_EDID;
        break;
    case VIRTIO_GPU_CMD_SET_SCANOUT:
        result = screen ? set_scanout(&command.scanout) : VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID;
        break;
    case VIRTIO_GPU_CMD_RESOURCE_FLUSH:
        if (screen && shown && shown == command.flush.resource_id) result = show();
        break;
    case VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D: {
        struct virtio_gpu_transfer_to_host_2d *t = &command.transfer_2d;
        struct virgl_box box = {t->r.x, t->r.y, 0, t->r.width, t->r.height, 1};
        if (virgl.transfer_write_iov(t->resource_id, 0, 0, 0, 0, &box, t->offset, NULL, 0))
            result = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
        break;
    }
    case VIRTIO_GPU_CMD_RESOURCE_UNREF:
        if (shown == command.unref.resource_id) shown = 0;
        detach(command.unref.resource_id);
        virgl.resource_unref(command.unref.resource_id);
        break;
    case VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING:
        result = attach(request, &command.attach);
        break;
    case VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING:
        detach(command.unref.resource_id);
        break;
    case VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D:
    case VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D: {
        struct virtio_gpu_transfer_host_3d *t = &command.transfer;
        struct virgl_box box = {t->box.x, t->box.y, t->box.z, t->box.w, t->box.h, t->box.d};
        int error = command.hdr.type == VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D
            ? virgl.transfer_write_iov(t->resource_id, context, t->level, t->stride,
                                       t->layer_stride, &box, t->offset, NULL, 0)
            : virgl.transfer_read_iov(t->resource_id, context, t->level, t->stride,
                                      t->layer_stride, &box, t->offset, NULL, 0);
        if (error) result = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
        break;
    }
    case VIRTIO_GPU_CMD_SUBMIT_3D:
        result = submit(request, &command.submit);
        break;
    default:
        result = VIRTIO_GPU_RESP_ERR_UNSPEC;
    }
    if (result >= VIRTIO_GPU_RESP_ERR_UNSPEC)
        printf("Guest command %x failed: %x\n", command.hdr.type, result);
    reply.hdr.type = result;
    bool fenced = command.hdr.flags & VIRTIO_GPU_FLAG_FENCE;
    if (fenced) {
        reply.hdr.flags = VIRTIO_GPU_FLAG_FENCE;
        reply.hdr.fence_id = command.hdr.fence_id;
        reply.hdr.ctx_id = context;
    }
    uint32_t sent = scatter(request->out, request->out_count, &reply, length);
    if (fenced && !virgl.create_fence(last_fence + 1, context)) {
        struct waiting *entry = malloc(sizeof(*entry));
        if (!entry) stop("out of memory");
        *entry = (struct waiting){NULL, ++last_fence, request->queue, request->head, sent};
        *waiting_end = entry;
        waiting_end = &entry->next;
    } else {
        complete(request->queue, request->head, sent);
    }
}

static void serve(struct queue *queue) {
    static struct request request;
    if (!queue->enabled) return;
    while (queue->next != __atomic_load_n(&queue->avail->idx, __ATOMIC_ACQUIRE)) {
        request.queue = queue;
        request.head = queue->avail->ring[queue->next++ % queue->size];
        if (collect(&request)) stop("the guest sent an invalid buffer");
        if (queue == queues) handle(&request);
        else complete(queue, request.head, 0);
    }
}

static void set_memory(const struct message *message, const int *fds, int count) {
    /* Queues and pictures keep pointers into the first table. */
    if (regions[0].host) stop("guest memory cannot change");
    if (!message->memory.count || message->memory.count > 2 || (int)message->memory.count != count)
        stop("invalid guest memory table");
    for (uint32_t i = 0; i < message->memory.count; ++i) {
        void *host = mmap(NULL, message->memory.region[i].size, PROT_READ | PROT_WRITE, MAP_SHARED,
                          fds[i], message->memory.region[i].offset);
        if (host == MAP_FAILED) stop("cannot map guest memory: %s", strerror(errno));
        regions[i].guest = message->memory.region[i].guest;
        regions[i].size = message->memory.region[i].size;
        regions[i].host = host;
    }
}

static void set_ring(struct queue *queue, const struct message *message) {
    uint32_t size = queue->size;
    if (!size || size > MAX_RING || size & (size - 1)) stop("invalid queue size");
    queue->desc = guest(message->ring.desc, size * sizeof(struct vring_desc));
    queue->avail = guest(message->ring.avail, sizeof(struct vring_avail) + size * 2);
    queue->used = guest(message->ring.used,
                        sizeof(struct vring_used) + size * sizeof(struct vring_used_elem));
    if (!queue->desc || !queue->avail || !queue->used) stop("queue outside guest memory");
}

static void replace(int *slot, int *fd) {
    if (*slot >= 0) close(*slot);
    *slot = *fd;
    *fd = -1;
}

/* Handles one message from UML. False when it has disconnected. */
static bool control(int socket) {
    static struct message message;
    memset(&message, 0, sizeof(message));
    int fds[2] = {-1, -1}, count = 0;
    union { char bytes[CMSG_SPACE(sizeof(fds))]; struct cmsghdr align; } ancillary;
    struct iovec part = {&message, HEADER};
    struct msghdr header = {.msg_iov = &part, .msg_iovlen = 1, .msg_control = &ancillary,
                            .msg_controllen = sizeof(ancillary)};
    ssize_t got = recvmsg(socket, &header, MSG_CMSG_CLOEXEC | MSG_WAITALL);
    if (got == 0 || (got < 0 && errno == ECONNRESET)) return false;
    if (got != HEADER || message.size > sizeof(message) - HEADER) stop("invalid message from UML");
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&header); c; c = CMSG_NXTHDR(&header, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            memcpy(fds, CMSG_DATA(c), count * sizeof(int));
        }
    if (message.size && recv(socket, (char *)&message + HEADER, message.size, MSG_WAITALL) !=
        (ssize_t)message.size) return false;

    uint32_t index = message.request == SET_VRING_KICK || message.request == SET_VRING_CALL ||
        message.request == SET_VRING_ERR ? message.number & 255 : message.state.index;
    bool ring = (message.request >= SET_VRING_NUM && message.request <= SET_VRING_ERR) ||
        message.request == SET_VRING_ENABLE;
    if (ring && index >= QUEUES) stop("invalid queue number");
    struct queue *queue = ring ? &queues[index] : NULL;
    bool reply = false;
    switch (message.request) {
    case GET_FEATURES:
        message.number = FEATURES | (screen ? 1ull << VIRTIO_GPU_F_EDID : 0);
        reply = true;
        break;
    case GET_PROTOCOL_FEATURES:
        message.number = PROTOCOL_FEATURES;
        reply = true;
        break;
    case GET_QUEUE_NUM:
        message.number = QUEUES;
        reply = true;
        break;
    case SET_FEATURES: case SET_PROTOCOL_FEATURES: case SET_OWNER: case SET_CONFIG:
    case SET_VRING_ERR:
        break;
    case SET_MEM_TABLE:
        set_memory(&message, fds, count);
        break;
    case SET_VRING_NUM:
        if (queue->enabled) stop("queue resized while in use");
        queue->size = message.state.value;
        queue->desc = NULL;  /* SET_VRING_ADDR must check the new size. */
        break;
    case SET_VRING_BASE:
        queue->next = message.state.value;
        break;
    case GET_VRING_BASE:
        queue->enabled = false;
        message.state.value = queue->next;
        message.size = 8;
        break;
    case SET_VRING_ADDR:
        set_ring(queue, &message);
        break;
    case SET_VRING_KICK:
        replace(&queue->kick, &fds[0]);
        break;
    case SET_VRING_CALL:
        replace(&queue->call, &fds[0]);
        break;
    case SET_VRING_ENABLE:
        if (message.state.value && !queue->desc) stop("queue enabled before setup");
        queue->enabled = message.state.value;
        serve(queue);
        break;
    case GET_CONFIG: {
        struct virtio_gpu_config config = {.num_scanouts = screen != NULL, .num_capsets = 2};
        uint8_t space[sizeof(message.config.data)] = {0};
        memcpy(space, &config, sizeof(config));
        if (message.config.offset > sizeof(space) ||
            message.config.size > sizeof(space) - message.config.offset)
            stop("invalid configuration request");
        memcpy(message.config.data, space + message.config.offset, message.config.size);
        break;
    }
    default:
        stop("unknown request %u from UML", message.request);
    }
    for (int i = 0; i < 2; ++i) if (fds[i] >= 0) close(fds[i]);
    if (reply) message.size = sizeof(message.number);
    bool answer = reply || message.request == GET_CONFIG || message.request == GET_VRING_BASE;
    if (!answer && message.flags & MESSAGE_NEED_REPLY) {
        message.number = 0;
        message.size = sizeof(message.number);
        answer = true;
    }
    if (answer) {
        message.flags = MESSAGE_VERSION | MESSAGE_REPLY;
        if (send(socket, &message, HEADER + message.size, MSG_NOSIGNAL) !=
            (ssize_t)(HEADER + message.size)) return false;
    }
    return true;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 3 && argc != 5 && argc != 6) return 2;
    if (argc >= 5) {
        int fd = atoi(argv[3]);
        struct stat st;
        struct uml_mailbox header;
        if (fstat(fd, &st) || pread(fd, &header, sizeof(header), 0) != sizeof(header))
            stop("cannot read the screen header");
        /* Older Termux viewers leave the size fields at zero. */
        if (header.width || header.height) {
            width = header.width;
            height = header.height;
        }
        if (!UML_SIZE_VALID(width, height) || st.st_size != UML_HEADER + 12 * width * height)
            stop("invalid screen size");
        screen = mmap(NULL, st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (screen == MAP_FAILED) stop("cannot open the screen: %s", strerror(errno));
        ready = atoi(argv[4]);
    }
    signal(SIGPIPE, SIG_IGN);  /* UML may exit while a command is running. */
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    if (snprintf(address.sun_path, sizeof(address.sun_path), "%s.new", argv[2]) >=
        (int)sizeof(address.sun_path)) stop("the socket path is too long");
    for (int i = 0; i < QUEUES; ++i) queues[i].kick = queues[i].call = -1;
    virgl_start(argv[1], VIRGL_RENDERER_THREAD_SYNC, on_fence);
    if (argc == 6) {
        int channel = atoi(argv[5]);
        virgl.force_ctx_0();
        for (int i = 0; i < 3; ++i) {
            AHardwareBuffer *buffer = NULL;
            if (!AHardwareBuffer_recvHandleFromUnixSocket(channel, &buffer)) {
                slots[i] = import_slot(buffer);
                AHardwareBuffer_release(buffer);
            }
            if (!slots[i]) {
                printf("Shared GPU buffers unavailable; using CPU readback\n");
                memset(slots, 0, sizeof(slots));
                break;
            }
        }
        close(channel);
    }
    int fence_fd = virgl.get_poll_fd();
    int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    unlink(address.sun_path);
    /* The name appears only once a connection will succeed. */
    if (listener < 0 || bind(listener, (void *)&address, sizeof(address)) || listen(listener, 1) ||
        rename(address.sun_path, argv[2]))
        stop("cannot listen: %s", strerror(errno));
    printf("GPU ready%s\n", fence_fd < 0 ? " (polling)" : "");
    int socket = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
    close(listener);
    unlink(argv[2]);
    if (socket < 0) stop("cannot accept: %s", strerror(errno));
    for (;;) {
        struct pollfd events[QUEUES + 2] = {{socket, POLLIN, 0}, {fence_fd, POLLIN, 0}};
        for (int i = 0; i < QUEUES; ++i)
            events[i + 2] = (struct pollfd){queues[i].kick, POLLIN, 0};
        /* Without a fence descriptor, look again soon while the GPU is working. */
        struct timespec soon = {0, 200000};
        if (ppoll(events, QUEUES + 2, waiting && fence_fd < 0 ? &soon : NULL, NULL) < 0) {
            if (errno == EINTR) continue;
            stop("poll: %s", strerror(errno));
        }
        for (int i = 0; i < QUEUES; ++i) {
            uint64_t kicks;
            if (events[i + 2].revents && read(queues[i].kick, &kicks, sizeof(kicks)) > 0)
                serve(&queues[i]);
        }
        if (waiting || events[1].revents) virgl.poll();
        if (events[0].revents && !control(socket)) break;
    }
    return virgl_errors != 0;
}
