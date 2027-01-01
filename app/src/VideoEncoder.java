package dev.rajab.umlapp;

import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.os.SystemClock;
import android.os.Bundle;
import android.view.Surface;

import java.io.IOException;
import java.io.DataOutputStream;
import java.nio.ByteBuffer;

/** Hardware AVC output for the guest surface, independent of Android screen capture. */
final class VideoEncoder implements AutoCloseable {
    final Surface surface;
    private final MediaCodec codec;
    private final MediaCodec.BufferInfo output = new MediaCodec.BufferInfo();
    private byte[] scratch = new byte[0];

    VideoEncoder(Settings.Resolution size) throws IOException {
        String mime = MediaFormat.MIMETYPE_VIDEO_AVC;
        MediaFormat format = MediaFormat.createVideoFormat(mime, size.width, size.height);
        format.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
        format.setInteger(MediaFormat.KEY_BIT_RATE, 6000000);
        format.setInteger(MediaFormat.KEY_FRAME_RATE, 30);
        format.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1);
        MediaCodec found = null;
        for (MediaCodecInfo info : new MediaCodecList(MediaCodecList.REGULAR_CODECS).getCodecInfos()) {
            if (!info.isEncoder() || !info.isHardwareAccelerated()) continue;
            for (String type : info.getSupportedTypes()) {
                if (mime.equals(type) && info.getCapabilitiesForType(type).isFormatSupported(format)) {
                    found = MediaCodec.createByCodecName(info.getName());
                    break;
                }
            }
            if (found != null) break;
        }
        if (found == null) throw new IOException("No hardware H.264 encoder for " + size + ".");
        codec = found;
        Surface input = null;
        try {
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            input = codec.createInputSurface();
            codec.start();
            surface = input;
        } catch (RuntimeException e) {
            if (input != null) input.release();
            codec.release();
            throw e;
        }
    }

    String checkFrame() throws IOException {
        codec.signalEndOfInputStream();
        long deadline = SystemClock.elapsedRealtime() + 2500;
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        while (SystemClock.elapsedRealtime() < deadline) {
            int index = codec.dequeueOutputBuffer(info, 50000);
            if (index < 0) continue;
            codec.releaseOutputBuffer(index, false);
            if (info.size > 0 && (info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0)
                return codec.getName() + " encoded a " + info.size + "-byte H.264 keyframe.";
            if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) break;
        }

        throw new IOException("No keyframe yet. Wait for the Alpine desktop and try again.");
    }

    /** Drain one access unit without holding the guest's display lock during I/O. */
    boolean drain(DataOutputStream out, long timeoutUs, boolean framed) throws IOException {
        int index = codec.dequeueOutputBuffer(output, timeoutUs);
        if (index < 0) return index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED;
        try {
            if (output.size > 0) {
                ByteBuffer buffer = codec.getOutputBuffer(index);
                if (buffer == null) throw new IOException("Encoder returned no data.");
                if (scratch.length < output.size) scratch = new byte[output.size];
                buffer.get(scratch, 0, output.size);
            }
        } finally {
            codec.releaseOutputBuffer(index, false);
        }
        if (output.size > 0) {
            if (framed) {
                out.writeInt(output.size);
                out.writeInt(output.flags);
                out.writeLong(output.presentationTimeUs);
            }
            out.write(scratch, 0, output.size);
        }
        return true;
    }

    /** Lets a viewer that had to skip frames continue, even while the desktop is idle. */
    void requestKeyFrame() {
        Bundle request = new Bundle();
        request.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
        codec.setParameters(request);
    }

    @Override public void close() {
        surface.release();
        codec.release();
    }
}
