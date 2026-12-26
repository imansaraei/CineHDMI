package com.cinehdmi.uvc;

final class QuestUvcNative {
    static {
        System.loadLibrary("usb");
        System.loadLibrary("questuvc");
    }

    private QuestUvcNative() {}

    static native int connectVideoNative(int deviceFd, int width, int height, int fps, int libuvcFrameFormat);
    static native boolean startVideoNative();
    static native void stopVideoNative();
    static native void disconnectVideoNative();
    static native int getMeasuredVideoFpsNative();
    static native int getVideoWidthNative();
    static native int getVideoHeightNative();
    static native long getCapturedFrameCountNative();
    static native int getLastVideoErrorCodeNative();
    static native int getUsbDeviceSpeedNative();

    static native boolean connectAudioNative(
            int deviceFd,
            int jAudioFormat,
            int samplingFrequency,
            int subFrameSize,
            int channelCount,
            int jAudioPerfMode,
            int outputFramesPerBuffer
    );
    static native boolean startAudioNative();
    static native void stopAudioNative();
    static native void disconnectAudioNative();
    static native void setAudioMutedNative(boolean muted);
    static native int getMeasuredAudioRateNative();
}
