/*
 * Adapted from facebookexperimental/usb-video (Apache 2.0).
 */
package com.cinehdmi.uvc;

import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbInterface;

final class UsbDeviceExt {
    private UsbDeviceExt() {}

    static boolean isUvcDevice(UsbDevice device) {
        if (device == null) {
            return false;
        }
        int cls = device.getDeviceClass();
        if (isVideoOrAudioClass(cls)) {
            return true;
        }
        if (cls == UsbConstants.USB_CLASS_MISC) {
            int count = device.getInterfaceCount();
            for (int i = 0; i < count; i++) {
                UsbInterface iface = device.getInterface(i);
                if (iface != null && isVideoOrAudioClass(iface.getInterfaceClass())) {
                    return true;
                }
            }
        }
        return false;
    }

    private static boolean isVideoOrAudioClass(int cls) {
        return cls == UsbConstants.USB_CLASS_VIDEO || cls == UsbConstants.USB_CLASS_AUDIO;
    }

    static String displayName(UsbDevice device) {
        if (device == null) {
            return "None";
        }
        String product = device.getProductName();
        if (product != null && !product.isEmpty()) {
            return product;
        }
        return String.format("USB %04X:%04X", device.getVendorId(), device.getProductId());
    }

    static String loggingName(UsbDevice device) {
        if (device == null) {
            return "null";
        }
        return String.format(
                "%s (%s by %s, 0x%04x:0x%04x)",
                device.getDeviceName(),
                device.getProductName(),
                device.getManufacturerName(),
                device.getVendorId(),
                device.getProductId()
        );
    }
}
