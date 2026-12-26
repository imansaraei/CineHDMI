package com.cinehdmi.uvc;

import android.Manifest;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbManager;
import android.media.AudioManager;
import android.media.AudioTrack;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.util.Log;

import java.util.Map;

/**
 * Unity-facing controller managing UVC/UAC HDMI capture card lifecycle,
 * permissions, format negotiation, and native streaming threads.
 * Pure Java (zero AndroidX / Kotlin stdlib runtime dependencies).
 */
public final class QuestUvcSession {
    private static final String TAG = "QuestUvcSession";
    private static final String ACTION_USB_PERMISSION = "com.cinehdmi.uvc.USB_PERMISSION";
    private static final String PERM_HORIZON_USB_CAMERA = "horizonos.permission.USB_CAMERA";
    private static final long WATCHDOG_INTERVAL_MS = 2000L;
    private static final long WATCHDOG_STALL_MS = 4000L;
    private static final int MAX_AUTO_RECOVERIES = 2;

    public static final int STATE_NO_DEVICE = 0;
    public static final int STATE_NEEDS_CAMERA_PERMISSION = 1;
    public static final int STATE_REQUESTING_USB_PERMISSION = 2;
    public static final int STATE_PERMISSION_DENIED = 3;
    public static final int STATE_CONNECTING = 4;
    public static final int STATE_STREAMING = 5;
    public static final int STATE_ERROR = 6;

    private static final QuestUvcSession INSTANCE = new QuestUvcSession();

    public static QuestUvcSession getInstance() {
        return INSTANCE;
    }

    private Context appContext;
    private UsbManager usbManager;
    private HandlerThread workerThread;
    private Handler workerHandler;
    private boolean receiversRegistered = false;

    private UsbDevice activeDevice;
    private VideoStreamingConnection videoConnection;
    private AudioStreamingConnection audioConnection;
    private boolean audioStarted = false;
    private boolean videoStarted = false;
    private long lastObservedFrameCount = 0L;
    private long lastFrameProgressElapsedMs = 0L;
    private int autoRecoveryAttempts = 0;

    private final Runnable stallWatchdog = new Runnable() {
        @Override
        public void run() {
            if (state != STATE_STREAMING || !videoStarted || activeDevice == null) {
                return;
            }
            if (!isStillEnumerated(activeDevice)) {
                return;
            }
            long frames = getCapturedFrameCount();
            long now = SystemClock.elapsedRealtime();
            if (frames > lastObservedFrameCount) {
                lastObservedFrameCount = frames;
                lastFrameProgressElapsedMs = now;
            } else if ((now - lastFrameProgressElapsedMs) >= WATCHDOG_STALL_MS) {
                if (autoRecoveryAttempts < MAX_AUTO_RECOVERIES) {
                    autoRecoveryAttempts++;
                    Log.w(TAG, "UVC stream stalled at " + frames + " frames for "
                            + (now - lastFrameProgressElapsedMs) + "ms; auto-recovering ("
                            + autoRecoveryAttempts + "/" + MAX_AUTO_RECOVERIES + ")");
                    connectAndStart(activeDevice);
                    return;
                }
                Log.w(TAG, "UVC stream stalled at " + frames
                        + " frames; max auto-recoveries (" + MAX_AUTO_RECOVERIES + ") reached");
                return;
            }
            if (workerHandler != null) {
                workerHandler.postDelayed(this, WATCHDOG_INTERVAL_MS);
            }
        }
    };

    // Thread-safe status snapshot polled by Unity C#
    private volatile int state = STATE_NO_DEVICE;
    private volatile String statusMessage = "Waiting for HDMI capture card";
    private volatile String deviceName = "None";
    private volatile String usbSpeedLabel = "Unknown";
    private volatile String videoFormatLabel = "None";
    private volatile String audioFormatLabel = "None";
    private volatile boolean audioMuted = false;
    private volatile int configuredWidth = 0;
    private volatile int configuredHeight = 0;
    private volatile int targetFps = 60;

    private final BroadcastReceiver usbEventReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            if (intent == null || intent.getAction() == null) {
                return;
            }
            String action = intent.getAction();
            UsbDevice device = extractUsbDevice(intent);
            if (ACTION_USB_PERMISSION.equals(action)) {
                Log.i(TAG, "USB permission callback received for " + UsbDeviceExt.loggingName(device));
                postWorker(() -> handlePermissionResult(device));
            } else if (UsbManager.ACTION_USB_DEVICE_ATTACHED.equals(action)) {
                if (UsbDeviceExt.isUvcDevice(device)) {
                    Log.i(TAG, "UVC device attached: " + UsbDeviceExt.loggingName(device));
                    postWorker(() -> {
                        autoRecoveryAttempts = 0;
                        evaluateDevices();
                    });
                }
            } else if (UsbManager.ACTION_USB_DEVICE_DETACHED.equals(action)) {
                if (device != null && activeDevice != null
                        && device.getDeviceName().equals(activeDevice.getDeviceName())) {
                    Log.i(TAG, "Active UVC device detached: " + UsbDeviceExt.loggingName(device));
                    postWorker(() -> {
                        teardownStreaming();
                        autoRecoveryAttempts = 0;
                        state = STATE_NO_DEVICE;
                        deviceName = "None";
                        usbSpeedLabel = "Unknown";
                        videoFormatLabel = "None";
                        audioFormatLabel = "None";
                        statusMessage = "Capture card disconnected";
                        evaluateDevices();
                    });
                }
            }
        }
    };

    private QuestUvcSession() {}

    public synchronized void initialize(Context context) {
        if (context == null) {
            return;
        }
        if (appContext == null) {
            appContext = context.getApplicationContext();
            usbManager = (UsbManager) appContext.getSystemService(Context.USB_SERVICE);
        }
        if (workerThread == null) {
            workerThread = new HandlerThread("QuestUvcWorker");
            workerThread.start();
            workerHandler = new Handler(workerThread.getLooper());
        }
        if (!receiversRegistered) {
            IntentFilter usbFilter = new IntentFilter();
            usbFilter.addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED);
            usbFilter.addAction(UsbManager.ACTION_USB_DEVICE_DETACHED);
            appContext.registerReceiver(usbEventReceiver, usbFilter);

            IntentFilter permFilter = new IntentFilter(ACTION_USB_PERMISSION);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                appContext.registerReceiver(usbEventReceiver, permFilter, Context.RECEIVER_NOT_EXPORTED);
            } else {
                appContext.registerReceiver(usbEventReceiver, permFilter);
            }
            receiversRegistered = true;
            Log.i(TAG, "QuestUvcSession initialized");
        }
        // Trigger initial library load on main or worker thread and scan USB devices
        postWorker(this::evaluateDevices);
    }

    public void retry() {
        postWorker(() -> {
            teardownStreaming();
            autoRecoveryAttempts = 0;
            state = STATE_NO_DEVICE;
            evaluateDevices(true);
        });
    }

    public void onPermissionsUpdated() {
        postWorker(() -> evaluateDevices(false));
    }

    public void setAudioMuted(boolean muted) {
        audioMuted = muted;
        try {
            QuestUvcNative.setAudioMutedNative(muted);
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    public boolean isAudioMuted() {
        return audioMuted;
    }

    public synchronized void release() {
        if (workerHandler != null) {
            postWorker(this::teardownStreaming);
        }
        if (receiversRegistered && appContext != null) {
            try {
                appContext.unregisterReceiver(usbEventReceiver);
            } catch (Exception ignored) {
            }
            receiversRegistered = false;
        }
        if (workerThread != null) {
            workerThread.quitSafely();
            workerThread = null;
            workerHandler = null;
        }
    }

    // --- Status getters for Unity polling ---
    public int getState() { return state; }
    public boolean isStreaming() { return state == STATE_STREAMING && videoStarted; }
    public String getStatusMessage() { return statusMessage; }
    public String getDeviceName() { return deviceName; }
    public String getUsbSpeedLabel() { return usbSpeedLabel; }
    public String getVideoFormatLabel() { return videoFormatLabel; }
    public String getAudioFormatLabel() { return audioFormatLabel; }
    public int getConfiguredWidth() { return configuredWidth; }
    public int getConfiguredHeight() { return configuredHeight; }
    public int getMeasuredVideoFps() {
        try { return videoStarted ? QuestUvcNative.getMeasuredVideoFpsNative() : 0; }
        catch (Throwable t) { return 0; }
    }
    public long getCapturedFrameCount() {
        try { return videoStarted ? QuestUvcNative.getCapturedFrameCountNative() : 0L; }
        catch (Throwable t) { return 0L; }
    }
    public int getMeasuredAudioRate() {
        try { return audioStarted ? QuestUvcNative.getMeasuredAudioRateNative() : 0; }
        catch (Throwable t) { return 0; }
    }

    private void postWorker(Runnable r) {
        if (workerHandler != null) {
            workerHandler.post(r);
        }
    }

    private void evaluateDevices() {
        evaluateDevices(false);
    }

    private void evaluateDevices(boolean forcePermissionRequest) {
        if (usbManager == null || appContext == null) {
            state = STATE_ERROR;
            statusMessage = "UsbManager unavailable";
            return;
        }
        if (videoStarted && activeDevice != null && isStillEnumerated(activeDevice)) {
            return;
        }

        UsbDevice candidate = findFirstUvcDevice();
        if (candidate == null) {
            teardownStreaming();
            activeDevice = null;
            deviceName = "None";
            usbSpeedLabel = "Unknown";
            videoFormatLabel = "None";
            audioFormatLabel = "None";
            state = STATE_NO_DEVICE;
            statusMessage = "Plug in USB 3.0 HDMI capture card";
            return;
        }

        activeDevice = candidate;
        deviceName = UsbDeviceExt.displayName(candidate);

        if (!hasUsbCameraPermission() || !hasCameraPermission()) {
            state = STATE_NEEDS_CAMERA_PERMISSION;
            statusMessage = "Approve 'Connected cameras' permission (press A)";
            return;
        }

        if (!usbManager.hasPermission(candidate)) {
            if (forcePermissionRequest || state != STATE_REQUESTING_USB_PERMISSION) {
                requestUsbPermission(candidate);
            }
            return;
        }

        connectAndStart(candidate);
    }

    private void handlePermissionResult(UsbDevice device) {
        UsbDevice target = device != null ? device : findFirstUvcDevice();
        if (target == null) {
            evaluateDevices();
            return;
        }
        if (usbManager.hasPermission(target)) {
            Log.i(TAG, "USB permission granted for " + UsbDeviceExt.loggingName(target));
            activeDevice = target;
            deviceName = UsbDeviceExt.displayName(target);
            connectAndStart(target);
        } else {
            Log.w(TAG, "USB permission denied for " + UsbDeviceExt.loggingName(target));
            state = STATE_PERMISSION_DENIED;
            statusMessage = "USB permission denied (press A to retry)";
        }
    }

    private void requestUsbPermission(UsbDevice device) {
        state = STATE_REQUESTING_USB_PERMISSION;
        statusMessage = "Approve USB prompt for " + UsbDeviceExt.displayName(device);
        Intent intent = new Intent(ACTION_USB_PERMISSION);
        intent.setPackage(appContext.getPackageName());
        int flags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            flags |= PendingIntent.FLAG_MUTABLE;
        }
        PendingIntent pi = PendingIntent.getBroadcast(appContext, 0, intent, flags);
        usbManager.requestPermission(device, pi);
    }

    private void connectAndStart(UsbDevice device) {
        teardownStreaming();
        state = STATE_CONNECTING;
        statusMessage = "Opening " + UsbDeviceExt.displayName(device) + "...";

        UsbDeviceConnection videoUsbConn = usbManager.openDevice(device);
        if (videoUsbConn == null) {
            state = STATE_ERROR;
            statusMessage = "Failed to open USB video device";
            return;
        }

        videoConnection = new VideoStreamingConnection(device, videoUsbConn);
        VideoStreamingConnection.VideoFormat best = videoConnection.findBestFormat(1920, 1080, targetFps);
        if (best == null) {
            teardownStreaming();
            state = STATE_ERROR;
            statusMessage = "No supported UVC format (YUY2/NV12/UYVY/MJPG)";
            return;
        }

        // Try best format first, then fall back down up to 8 top-ranked distinct formats
        VideoStreamingConnection.VideoFormat chosen = tryConfigureAndStartVideo(best);
        if (chosen == null) {
            int attempts = 0;
            for (VideoStreamingConnection.VideoFormat fallback : videoConnection.getSupportedFormats()) {
                if (fallback == best) continue;
                if (++attempts > 8) break;
                chosen = tryConfigureAndStartVideo(fallback);
                if (chosen != null) break;
            }
        }

        if (chosen == null) {
            teardownStreaming();
            state = STATE_ERROR;
            statusMessage = "Failed to start UVC stream (" + best.label() + ")";
            return;
        }

        videoStarted = true;
        configuredWidth = chosen.width;
        configuredHeight = chosen.height;
        videoFormatLabel = chosen.label();

        // Try UAC audio (non-fatal if device has no audio interface or mic permission missing)
        tryStartAudio(device);

        usbSpeedLabel = formatUsbSpeed(safeGetUsbSpeed());
        lastObservedFrameCount = getCapturedFrameCount();
        lastFrameProgressElapsedMs = SystemClock.elapsedRealtime();
        state = STATE_STREAMING;
        statusMessage = "Live HDMI active (" + videoFormatLabel + ")";
        if (workerHandler != null) {
            workerHandler.removeCallbacks(stallWatchdog);
            workerHandler.postDelayed(stallWatchdog, WATCHDOG_INTERVAL_MS);
        }
        Log.i(TAG, "Streaming started: " + deviceName + " | " + usbSpeedLabel + " | " + videoFormatLabel + " | audio=" + audioFormatLabel);
    }

    private VideoStreamingConnection.VideoFormat tryConfigureAndStartVideo(VideoStreamingConnection.VideoFormat fmt) {
        Log.i(TAG, "Trying UVC video format: " + fmt.label());
        int cfgState = QuestUvcNative.connectVideoNative(
                videoConnection.getDeviceFd(),
                fmt.width,
                fmt.height,
                fmt.fps,
                fmt.libuvcFormat
        );
        // VideoStreamerState.CONFIGURED == 2
        if (cfgState != 2) {
            Log.w(TAG, "Configure failed (state=" + cfgState + ") for " + fmt.label());
            QuestUvcNative.disconnectVideoNative();
            return null;
        }
        if (!QuestUvcNative.startVideoNative()) {
            Log.w(TAG, "Start failed for " + fmt.label());
            QuestUvcNative.disconnectVideoNative();
            return null;
        }
        return fmt;
    }

    private void tryStartAudio(UsbDevice device) {
        audioFormatLabel = "Disabled";
        if (!hasRecordAudioPermission()) {
            audioFormatLabel = "Needs Mic Perm";
            return;
        }
        UsbDeviceConnection audioUsbConn = usbManager.openDevice(device);
        if (audioUsbConn == null) {
            audioFormatLabel = "Unavailable";
            return;
        }
        audioConnection = new AudioStreamingConnection(device, audioUsbConn);
        if (!audioConnection.isSupported()) {
            audioFormatLabel = "None";
            audioConnection.close();
            audioConnection = null;
            return;
        }
        AudioManager am = (AudioManager) appContext.getSystemService(Context.AUDIO_SERVICE);
        int framesPerBuffer = 0;
        if (am != null) {
            String prop = am.getProperty(AudioManager.PROPERTY_OUTPUT_FRAMES_PER_BUFFER);
            if (prop != null) {
                try { framesPerBuffer = Integer.parseInt(prop); } catch (NumberFormatException ignored) {}
            }
        }
        boolean connected = QuestUvcNative.connectAudioNative(
                audioConnection.getDeviceFd(),
                audioConnection.getAndroidAudioFormat(),
                audioConnection.getSamplingFrequency(),
                audioConnection.getSubFrameSize(),
                audioConnection.getChannelCount(),
                AudioTrack.PERFORMANCE_MODE_LOW_LATENCY,
                framesPerBuffer
        );
        if (connected && QuestUvcNative.startAudioNative()) {
            audioStarted = true;
            QuestUvcNative.setAudioMutedNative(audioMuted);
            audioFormatLabel = audioConnection.getLabel();
        } else {
            QuestUvcNative.disconnectAudioNative();
            audioConnection.close();
            audioConnection = null;
            audioFormatLabel = "Start Failed";
        }
    }

    private void teardownStreaming() {
        if (workerHandler != null) {
            workerHandler.removeCallbacks(stallWatchdog);
        }
        if (audioStarted) {
            try { QuestUvcNative.stopAudioNative(); } catch (Throwable ignored) {}
            audioStarted = false;
        }
        try { QuestUvcNative.disconnectAudioNative(); } catch (Throwable ignored) {}
        if (audioConnection != null) {
            audioConnection.close();
            audioConnection = null;
        }

        if (videoStarted) {
            try { QuestUvcNative.stopVideoNative(); } catch (Throwable ignored) {}
            videoStarted = false;
        }
        try { QuestUvcNative.disconnectVideoNative(); } catch (Throwable ignored) {}
        if (videoConnection != null) {
            videoConnection.close();
            videoConnection = null;
        }
        configuredWidth = 0;
        configuredHeight = 0;
    }

    private UsbDevice findFirstUvcDevice() {
        Map<String, UsbDevice> map = usbManager.getDeviceList();
        if (map == null) {
            return null;
        }
        for (UsbDevice d : map.values()) {
            if (UsbDeviceExt.isUvcDevice(d)) {
                return d;
            }
        }
        return null;
    }

    private boolean isStillEnumerated(UsbDevice device) {
        Map<String, UsbDevice> map = usbManager.getDeviceList();
        return map != null && map.containsKey(device.getDeviceName());
    }

    private boolean hasCameraPermission() {
        return appContext.checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED;
    }

    private boolean hasUsbCameraPermission() {
        try {
            appContext.getPackageManager().getPermissionInfo(PERM_HORIZON_USB_CAMERA, 0);
            return appContext.checkSelfPermission(PERM_HORIZON_USB_CAMERA) == PackageManager.PERMISSION_GRANTED;
        } catch (PackageManager.NameNotFoundException e) {
            // Non-Horizon OS Android device: standard CAMERA permission suffices
            return hasCameraPermission();
        }
    }

    private boolean hasRecordAudioPermission() {
        return appContext.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED;
    }

    private int safeGetUsbSpeed() {
        try { return QuestUvcNative.getUsbDeviceSpeedNative(); }
        catch (Throwable t) { return 0; }
    }

    private static String formatUsbSpeed(int libusbSpeed) {
        switch (libusbSpeed) {
            case 1: return "USB 1.1 Low";
            case 2: return "USB 1.1 Full";
            case 3: return "USB 2.0 High";
            case 4: return "USB 3.0 Super";
            case 5: return "USB 3.1 Super+";
            default: return "Unknown";
        }
    }

    @SuppressWarnings("deprecation")
    private static UsbDevice extractUsbDevice(Intent intent) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            return intent.getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice.class);
        }
        return intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
    }
}
