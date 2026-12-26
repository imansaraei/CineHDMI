/*
 * Adapted from facebookexperimental/usb-video (Apache 2.0).
 */
package com.cinehdmi.uvc;

import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.media.AudioFormat;
import android.util.Log;

import java.io.Closeable;
import java.nio.ByteBuffer;

final class AudioStreamingConnection implements Closeable {
    private static final String TAG = "QuestUvcAudioConn";

    private static final int UAC_AS_GENERAL = 0x01;
    private static final int UAC_AS_FORMAT = 0x02;
    private static final int UAC_FORMAT_TYPE_I_PCM = 0x01;
    private static final int UAC_FORMAT_TYPE_I_PCM8 = 0x02;
    private static final int UAC_FORMAT_TYPE_I_IEEE_FLOAT = 0x03;

    private final UsbDeviceConnection connection;
    private boolean supported = false;
    private int androidAudioFormat = -1;
    private int channelCount = 0;
    private int subFrameSize = 0;
    private int samplingFrequency = 0;

    AudioStreamingConnection(UsbDevice device, UsbDeviceConnection connection) {
        this.connection = connection;
        parseRawDescriptors(device, connection.getRawDescriptors());
    }

    int getDeviceFd() {
        return connection.getFileDescriptor();
    }

    boolean isSupported() {
        return supported && androidAudioFormat > 0 && channelCount > 0 && samplingFrequency > 0 && subFrameSize > 0;
    }

    int getAndroidAudioFormat() {
        return androidAudioFormat;
    }

    int getChannelCount() {
        return channelCount;
    }

    int getSubFrameSize() {
        return subFrameSize;
    }

    int getSamplingFrequency() {
        return samplingFrequency;
    }

    String getLabel() {
        if (!isSupported()) {
            return "None";
        }
        String fmt;
        switch (androidAudioFormat) {
            case AudioFormat.ENCODING_PCM_16BIT: fmt = "PCM16"; break;
            case AudioFormat.ENCODING_PCM_8BIT: fmt = "PCM8"; break;
            case AudioFormat.ENCODING_PCM_FLOAT: fmt = "PCMFloat"; break;
            default: fmt = "PCM"; break;
        }
        return fmt + " " + channelCount + "ch " + samplingFrequency + "Hz";
    }

    private void parseRawDescriptors(UsbDevice device, byte[] rawDescriptors) {
        if (rawDescriptors == null || rawDescriptors.length == 0) {
            return;
        }
        try {
            boolean foundInterface = false;
            boolean foundGeneral = false;
            boolean foundFormat = false;

            for (UsbDescriptorParser.Descriptor desc : new UsbDescriptorParser(rawDescriptors).parseAll()) {
                if (!foundInterface) {
                    if (desc.isAudioStreamingInterfaceWithEndpoints()) {
                        foundInterface = true;
                    }
                } else if (!foundGeneral) {
                    if (desc.isClassSpecificInterface() && desc.classSpecificSubtype() == UAC_AS_GENERAL && desc.bLength >= 7) {
                        ByteBuffer pack = desc.buffer;
                        pack.position(5);
                        int wFormatTag = UsbDescriptorParser.readU16(pack);
                        if (wFormatTag == UAC_FORMAT_TYPE_I_PCM) {
                            androidAudioFormat = AudioFormat.ENCODING_PCM_16BIT;
                            foundGeneral = true;
                        } else if (wFormatTag == UAC_FORMAT_TYPE_I_PCM8) {
                            androidAudioFormat = AudioFormat.ENCODING_PCM_8BIT;
                            foundGeneral = true;
                        } else if (wFormatTag == UAC_FORMAT_TYPE_I_IEEE_FLOAT) {
                            androidAudioFormat = AudioFormat.ENCODING_PCM_FLOAT;
                            foundGeneral = true;
                        }
                    }
                } else if (!foundFormat) {
                    if (desc.isClassSpecificInterface() && desc.classSpecificSubtype() == UAC_AS_FORMAT && desc.bLength >= 11) {
                        ByteBuffer pack = desc.buffer;
                        pack.position(4);
                        channelCount = UsbDescriptorParser.readU8(pack);
                        subFrameSize = UsbDescriptorParser.readU8(pack);
                        UsbDescriptorParser.readU8(pack); // bitResolution
                        int samFreqType = UsbDescriptorParser.readU8(pack);
                        if (samFreqType == 0 && pack.remaining() >= 6) {
                            int minFreq = UsbDescriptorParser.readU24(pack);
                            int maxFreq = UsbDescriptorParser.readU24(pack);
                            samplingFrequency = (48000 >= minFreq && 48000 <= maxFreq) ? 48000 : maxFreq;
                        } else if (samFreqType > 0) {
                            int bestFreq = 0;
                            for (int i = 0; i < samFreqType && pack.remaining() >= 3; i++) {
                                int freq = UsbDescriptorParser.readU24(pack);
                                if (freq == 48000) {
                                    bestFreq = 48000;
                                    break;
                                }
                                if (freq > bestFreq) {
                                    bestFreq = freq;
                                }
                            }
                            samplingFrequency = bestFreq;
                        }
                        foundFormat = true;
                    }
                } else if (desc.isEndpointIn()) {
                    supported = true;
                    Log.i(TAG, "Audio streaming supported on " + UsbDeviceExt.loggingName(device) + ": " + getLabel());
                    return;
                }
            }
        } catch (Exception e) {
            Log.e(TAG, "Failed parsing USB audio descriptors", e);
        }
    }

    @Override
    public void close() {
        try {
            connection.close();
        } catch (Exception e) {
            Log.w(TAG, "Error closing audio USB connection", e);
        }
    }
}
