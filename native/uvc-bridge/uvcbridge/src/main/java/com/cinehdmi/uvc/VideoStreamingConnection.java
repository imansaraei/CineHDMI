/*
 * Adapted from facebookexperimental/usb-video (Apache 2.0).
 */
package com.cinehdmi.uvc;

import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.util.Log;

import java.io.Closeable;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

final class VideoStreamingConnection implements Closeable {
    private static final String TAG = "QuestUvcVideoConn";

    private static final int UVC_VS_FORMAT_UNCOMPRESSED = 0x04;
    private static final int UVC_VS_FRAME_UNCOMPRESSED = 0x05;
    private static final int UVC_VS_FORMAT_MJPEG = 0x06;
    private static final int UVC_VS_FRAME_MJPEG = 0x07;
    private static final int UVC_VS_FORMAT_FRAME_BASED = 0x10;
    private static final int UVC_VS_FRAME_FRAME_BASED = 0x11;

    private static final Set<String> SUPPORTED_FOURCC = new HashSet<>(Arrays.asList(
            "YUY2", "UYVY", "NV12", "MJPG"
    ));

    static final class VideoFormat {
        final String fourcc;
        final int width;
        final int height;
        final int fps;
        final boolean isDefaultFps;
        final int libuvcFormat;

        VideoFormat(String fourcc, int width, int height, int fps, boolean isDefaultFps) {
            this.fourcc = fourcc;
            this.width = width;
            this.height = height;
            this.fps = fps;
            this.isDefaultFps = isDefaultFps;
            this.libuvcFormat = toLibuvcFormat(fourcc);
        }

        private static int toLibuvcFormat(String f) {
            switch (f) {
                case "YUY2": return 3;  // UVC_FRAME_FORMAT_YUYV
                case "UYVY": return 4;  // UVC_FRAME_FORMAT_UYVY
                case "MJPG": return 7;  // UVC_FRAME_FORMAT_MJPEG
                case "NV12": return 17; // UVC_FRAME_FORMAT_NV12
                default: return -1;
            }
        }

        int area() {
            return width * height;
        }

        String label() {
            return fourcc + " " + width + "x" + height + " @" + fps + "fps";
        }

        @Override
        public String toString() {
            return label();
        }
    }

    private final UsbDevice device;
    private final UsbDeviceConnection connection;
    private final List<VideoFormat> formats;

    VideoStreamingConnection(UsbDevice device, UsbDeviceConnection connection) {
        this.device = device;
        this.connection = connection;
        this.formats = parseRawDescriptors(connection.getRawDescriptors());
        Log.i(TAG, "Parsed " + formats.size() + " video format entries for " + UsbDeviceExt.loggingName(device));
        for (VideoFormat fmt : formats) {
            if (SUPPORTED_FOURCC.contains(fmt.fourcc)) {
                Log.i(TAG, "  supported: " + fmt.label());
            }
        }
    }

    int getDeviceFd() {
        return connection.getFileDescriptor();
    }

    List<VideoFormat> getSupportedFormats() {
        List<VideoFormat> out = new ArrayList<>();
        Set<String> seen = new HashSet<>();
        for (VideoFormat f : formats) {
            if (SUPPORTED_FOURCC.contains(f.fourcc) && f.libuvcFormat >= 0) {
                String key = f.label();
                if (seen.add(key)) {
                    out.add(f);
                }
            }
        }
        out.sort((a, b) -> Integer.compare(scoreFormat(b, 1920, 1080, 60), scoreFormat(a, 1920, 1080, 60)));
        return Collections.unmodifiableList(out);
    }

    VideoFormat findBestFormat(int targetW, int targetH, int targetFps) {
        List<VideoFormat> supported = getSupportedFormats();
        if (supported.isEmpty()) {
            return null;
        }
        // Rank candidates:
        // 1. Exact 1080p60 uncompressed (YUY2 > NV12 > UYVY > MJPG)
        // 2. Exact target resolution @ >= targetFps
        // 3. 720p60 before 1080p30 for smooth gaming latency, preferring uncompressed
        return Collections.max(supported, Comparator.comparingInt(f -> scoreFormat(f, targetW, targetH, targetFps)));
    }

    private static int scoreFormat(VideoFormat f, int targetW, int targetH, int targetFps) {
        int score = 0;
        boolean exactRes = (f.width == targetW && f.height == targetH);
        boolean hd720 = (f.width == 1280 && f.height == 720);
        boolean is16by9 = Math.abs((f.width * 9) - (f.height * 16)) <= 16;

        if (exactRes && f.fps >= targetFps) score += 10000;
        else if (exactRes && f.fps >= 50) score += 8500;
        else if (hd720 && f.fps >= targetFps) score += 7500;
        else if (exactRes && f.fps >= 30) score += 6500;
        else if (is16by9 && f.fps >= targetFps) score += 5000;
        else if (is16by9 && f.fps >= 30) score += 3000;

        // Format preference: uncompressed avoids MJPEG decode latency/artifacts
        switch (f.fourcc) {
            case "NV12": score += 450; break;
            case "YUY2": score += 420; break;
            case "UYVY": score += 380; break;
            case "MJPG": score += 200; break;
            default: break;
        }

        if (f.isDefaultFps) score += 25;
        score += Math.min(f.fps, 120) * 5;
        score += Math.min(f.area() / 10000, 300);
        return score;
    }

    private List<VideoFormat> parseRawDescriptors(byte[] rawDescriptors) {
        List<VideoFormat> out = new ArrayList<>();
        if (rawDescriptors == null || rawDescriptors.length == 0) {
            return out;
        }
        try {
            boolean inVideoCollection = false;
            boolean hasStreamingInterface = false;
            String currentFourcc = null;

            for (UsbDescriptorParser.Descriptor desc : new UsbDescriptorParser(rawDescriptors).parseAll()) {
                if (inVideoCollection && desc.isIad()) {
                    // Keep scanning only if we haven't found any formats yet (some composite cards have multiple IADs)
                    if (!out.isEmpty()) {
                        break;
                    }
                    inVideoCollection = desc.isVideoStreamingIad();
                    hasStreamingInterface = false;
                    currentFourcc = null;
                } else if (desc.isVideoStreamingIad()) {
                    inVideoCollection = true;
                    hasStreamingInterface = false;
                    currentFourcc = null;
                } else if (inVideoCollection && desc.isVideoStreamingInterface()) {
                    hasStreamingInterface = true;
                } else if (inVideoCollection && hasStreamingInterface && desc.isClassSpecificInterface()) {
                    int subtype = desc.classSpecificSubtype();
                    if (subtype == UVC_VS_FORMAT_UNCOMPRESSED && desc.bLength >= 27) {
                        currentFourcc = desc.getFourcc(5);
                    } else if (subtype == UVC_VS_FORMAT_MJPEG && desc.bLength >= 11) {
                        currentFourcc = "MJPG";
                    } else if (subtype == UVC_VS_FORMAT_FRAME_BASED && desc.bLength >= 21) {
                        String guid = desc.getFourcc(5);
                        currentFourcc = "H264".equals(guid) ? "H264" : null;
                    } else if ((subtype == UVC_VS_FRAME_UNCOMPRESSED || subtype == UVC_VS_FRAME_MJPEG)
                            && currentFourcc != null && desc.bLength >= 26) {
                        parseFrameDescriptor(desc.buffer, currentFourcc, out);
                    } else if (subtype == UVC_VS_FRAME_FRAME_BASED && "H264".equals(currentFourcc) && desc.bLength >= 30) {
                        ByteBuffer pack = desc.buffer;
                        pack.position(5);
                        int w = UsbDescriptorParser.readU16(pack);
                        int h = UsbDescriptorParser.readU16(pack);
                        pack.position(21);
                        int interval = UsbDescriptorParser.readI32(pack);
                        if (interval > 0 && w >= 160 && w <= 4096 && h >= 120 && h <= 2160) {
                            int fps = 10_000_000 / interval;
                            if (fps >= 1 && fps <= 120) {
                                out.add(new VideoFormat("H264", w, h, fps, true));
                            }
                        }
                    }
                }
            }
        } catch (Exception e) {
            Log.e(TAG, "Failed parsing USB video descriptors for " + UsbDeviceExt.loggingName(device), e);
        }
        return out;
    }

    private static boolean isSaneMode(int width, int height, int fps) {
        return width >= 160 && width <= 4096 && height >= 120 && height <= 2160 && fps >= 1 && fps <= 120;
    }

    private static void parseFrameDescriptor(ByteBuffer pack, String fourcc, List<VideoFormat> out) {
        pack.position(5);
        int width = UsbDescriptorParser.readU16(pack);
        int height = UsbDescriptorParser.readU16(pack);
        if (width < 160 || width > 4096 || height < 120 || height > 2160) {
            return;
        }
        pack.position(21);
        int defaultInterval = UsbDescriptorParser.readI32(pack);
        int defaultFps = defaultInterval > 0 ? Math.max(1, Math.round(10_000_000f / defaultInterval)) : 0;
        int intervalType = UsbDescriptorParser.readU8(pack);

        if (intervalType == 0) {
            if (pack.remaining() >= 12) {
                int minInterval = UsbDescriptorParser.readI32(pack);
                int maxInterval = UsbDescriptorParser.readI32(pack);
                if (isSaneMode(width, height, defaultFps)) {
                    out.add(new VideoFormat(fourcc, width, height, defaultFps, true));
                }
                if (minInterval > 0) {
                    int maxFps = Math.max(1, Math.round(10_000_000f / minInterval));
                    if (maxFps != defaultFps && isSaneMode(width, height, maxFps)) {
                        out.add(new VideoFormat(fourcc, width, height, maxFps, false));
                    }
                }
                if (maxInterval > 0) {
                    int minFps = Math.max(1, Math.round(10_000_000f / maxInterval));
                    if (minFps != defaultFps && isSaneMode(width, height, minFps)) {
                        out.add(new VideoFormat(fourcc, width, height, minFps, false));
                    }
                }
            }
        } else {
            for (int i = 0; i < intervalType && pack.remaining() >= 4; i++) {
                int interval = UsbDescriptorParser.readI32(pack);
                if (interval > 0) {
                    int fps = Math.max(1, Math.round(10_000_000f / interval));
                    if (isSaneMode(width, height, fps)) {
                        out.add(new VideoFormat(fourcc, width, height, fps, fps == defaultFps));
                    }
                }
            }
        }
    }

    @Override
    public void close() {
        try {
            connection.close();
        } catch (Exception e) {
            Log.w(TAG, "Error closing video USB connection", e);
        }
    }
}
