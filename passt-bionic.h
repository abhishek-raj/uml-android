/* Names passt expects from glibc or musl but Android's libc lacks. */
#include <inttypes.h>
#include <string.h>
#include <sys/param.h>
/* passt declares its own copies of these kernel header types. */
#define ipv6hdr kernel_ipv6hdr
#define ipv6_opt_hdr kernel_ipv6_opt_hdr
#include <linux/ipv6.h>
#undef ipv6hdr
#undef ipv6_opt_hdr
#define tcp_repair_opt kernel_tcp_repair_opt
#define TCP_NO_QUEUE KERNEL_TCP_NO_QUEUE
#define TCP_RECV_QUEUE KERNEL_TCP_RECV_QUEUE
#define TCP_SEND_QUEUE KERNEL_TCP_SEND_QUEUE
#define TCP_QUEUES_NR KERNEL_TCP_QUEUES_NR
#include <linux/tcp.h>
#undef tcp_repair_opt
#undef TCP_NO_QUEUE
#undef TCP_RECV_QUEUE
#undef TCP_SEND_QUEUE
#undef TCP_QUEUES_NR
#include <netinet/in.h>
#include <netinet/udp.h>
#include <linux/virtio_ring.h>
#ifndef MAXNS
#define MAXNS 3
#endif
#ifndef MAXDNSRCH
#define MAXDNSRCH 6
#endif
#ifndef _PATH_LOG
#define _PATH_LOG "/dev/log"
#endif
/* Termux has no getconf, which leaves passt's own PAGE_SIZE empty. */
#undef PAGE_SIZE
#define PAGE_SIZE HOST_PAGE_SIZE
/* Bionic reads members directly, but passt passes wrapper unions. */
#undef IN6_IS_ADDR_UNSPECIFIED
#define IN6_IS_ADDR_UNSPECIFIED(a) \
	(!memcmp((a), &in6addr_any, sizeof(struct in6_addr)))
#undef IN6_IS_ADDR_LOOPBACK
#define IN6_IS_ADDR_LOOPBACK(a) \
	(!memcmp((a), &in6addr_loopback, sizeof(struct in6_addr)))
/* Bionic's virtio_ring.h drops this helper from the kernel header. */
static inline int vring_need_event(uint16_t event, uint16_t new_idx, uint16_t old)
{
	return (uint16_t)(new_idx - event - 1) < (uint16_t)(new_idx - old);
}

#include <fcntl.h>
#include <unistd.h>
/*
 * Bionic records the owner of every descriptor. It allocates the table for
 * those from 128 up when one is first closed, which passt's seccomp filter
 * punishes with death. Do that here, before the filter exists.
 */
__attribute__((constructor)) static void allocate_fd_table(void)
{
	int fd = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 128);

	if (fd >= 0)
		close(fd);
}
