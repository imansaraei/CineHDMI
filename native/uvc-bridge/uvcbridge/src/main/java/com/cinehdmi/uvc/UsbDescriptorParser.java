/*
 * Adapted from facebookexperimental/usb-video (Apache 2.0).
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 */
package com.cinehdmi.uvc;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

final class UsbDescriptorParser {
    static final int USB_DT_DEVICE_INTERFACE = 0x04;
    static final int USB_DT_DEVICE_ENDPOINT = 0x05;
    static final int USB_DT_IAD = 0x0B;
    static final int USB_DT_CLASSSPECIFIC_INTERFACE = 0x24;
    static final int USB_ENDPOINT_DIR_IN = 0x80;

    private final byte[] rawDescriptors;

    UsbDescriptorParser(byte[] rawDescriptors) {
        this.rawDescriptors = rawDescriptors != null ? rawDescriptors : new byte[0];
    }

    List<Descriptor> parseAll() {
        List<Descriptor> list = new ArrayList<>();
        int pos = 0;
        while (pos + 2 <= rawDescriptors.length) {
            int len = rawDescriptors[pos] & 0xFF;
            if (len < 2 || pos + len > rawDescriptors.length) {
                break;
            }
            int type = rawDescriptors[pos + 1] & 0xFF;
            ByteBuffer buf = ByteBuffer.wrap(rawDescriptors, pos, len).slice().order(ByteOrder.LITTLE_ENDIAN);
            list.add(new Descriptor(pos, len, type, buf));
            pos += len;
        }
        return list;
    }

    static final class Descriptor {
        final int offset;
        final int bLength;
        final int bDescriptorType;
        final ByteBuffer buffer;

        Descriptor(int offset, int bLength, int bDescriptorType, ByteBuffer buffer) {
            this.offset = offset;
            this.bLength = bLength;
            this.bDescriptorType = bDescriptorType;
            this.buffer = buffer;
        }

        int getU8(int relOffset) {
            return buffer.get(relOffset) & 0xFF;
        }

        int getU16(int relOffset) {
            return buffer.getShort(relOffset) & 0xFFFF;
        }

        String getFourcc(int relOffset) {
            byte[] four = new byte[4];
            for (int i = 0; i < 4; i++) {
                four[i] = buffer.get(relOffset + i);
            }
            return new String(four, StandardCharsets.US_ASCII);
        }

        boolean isIad() {
            return bDescriptorType == USB_DT_IAD && bLength >= 8;
        }

        boolean isVideoStreamingIad() {
            return isIad() && getU8(4) == 0x0E && getU8(5) == 0x03;
        }

        boolean isVideoStreamingInterface() {
            return bDescriptorType == USB_DT_DEVICE_INTERFACE
                    && bLength >= 9
                    && getU8(5) == 0x0E
                    && getU8(6) == 0x02;
        }

        boolean isAudioStreamingInterfaceWithEndpoints() {
            return bDescriptorType == USB_DT_DEVICE_INTERFACE
                    && bLength >= 9
                    && getU8(4) > 0
                    && getU8(5) == 0x01
                    && getU8(6) == 0x02;
        }

        boolean isClassSpecificInterface() {
            return bDescriptorType == USB_DT_CLASSSPECIFIC_INTERFACE && bLength >= 3;
        }

        int classSpecificSubtype() {
            return getU8(2);
        }

        boolean isEndpointIn() {
            return bDescriptorType == USB_DT_DEVICE_ENDPOINT
                    && bLength >= 7
                    && (getU8(2) & USB_ENDPOINT_DIR_IN) == USB_ENDPOINT_DIR_IN;
        }
    }

    static int readU8(ByteBuffer pack) {
        return pack.get() & 0xFF;
    }

    static int readU16(ByteBuffer pack) {
        return pack.getShort() & 0xFFFF;
    }

    static int readU24(ByteBuffer pack) {
        int b0 = readU8(pack);
        int b1 = readU8(pack);
        int b2 = readU8(pack);
        return b0 | (b1 << 8) | (b2 << 16);
    }

    static int readI32(ByteBuffer pack) {
        return pack.getInt();
    }
}
