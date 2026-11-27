#!/bin/sh
set -e

DRV_NAME="aic8800"
DRV_VERSION="1.0.0"
FW_DEST="/lib/firmware/aic8800DC"

# Copy firmware (the driver reads /lib/firmware/aic8800DC/ at runtime)
sudo mkdir -p "${FW_DEST}"
sudo cp -r ../../fw/aic8800DC/* "${FW_DEST}/"

# Install the udev rule used to switch the device out of USB mass storage
# mode. Needs the "eject" package.
sudo install -p -m 644 ../../aic.rules /etc/udev/rules.d/aic.rules
sudo udevadm control --reload-rules 2>/dev/null || true

# Install via DKMS
make clean >/dev/null 2>&1 || true
sudo rm -rf /usr/src/${DRV_NAME}-${DRV_VERSION}
sudo mkdir -p /usr/src/${DRV_NAME}-${DRV_VERSION}
sudo cp -r . /usr/src/${DRV_NAME}-${DRV_VERSION}/
sudo dkms remove -m ${DRV_NAME} -v ${DRV_VERSION} --all >/dev/null 2>&1 || true
sudo dkms add -m ${DRV_NAME} -v ${DRV_VERSION}
sudo dkms build -m ${DRV_NAME} -v ${DRV_VERSION}
sudo dkms install -m ${DRV_NAME} -v ${DRV_VERSION}

cat <<'EOF'
If you encounter problems when installing drivers, check steps below:
1. Install the package "usb_modeswitch" (and "eject" for the udev rule),
   then run "lsusb" to see the vendor ID of the network card.
   You will see something similar to this "Bus 002 Device 005: ID {VID}:{DID} aicsemi Aic MSC".
   Then run "sudo usb_modeswitch -v {VID} -p {DID} -K".
   Notice that {VID} and {DID} are two specific codes, not really "{VID}" or "{DID}"!
2. You may have compiling problems. If you saw some text with red color when
   compiling, submit an issue with the log.
3. Your kernel is old. This driver is for Linux 6.1+ only.
EOF
