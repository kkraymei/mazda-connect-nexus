# SPDX-License-Identifier: AGPL-3.0-or-later
"""Find USB sticks the car can read (FAT32), one implementation per platform.

list_drives() returns Drive records; the GUI and the CLI only use this module, so adding
a platform means adding one function here.
"""
import os
import plistlib
import subprocess
import sys


class Drive:
    def __init__(self, root, label="", fs="", size=0, free=0, removable=True, system=False):
        self.root = root            # path to write to: "K:\\", "/Volumes/STICK", "/media/u/STICK"
        self.label = label
        self.fs = fs.upper()
        self.size = size
        self.free = free
        self.removable = removable
        self.system = system

    @property
    def fat32(self):
        return self.fs in ("FAT32", "VFAT", "MSDOS", "FAT")

    def problem(self):
        """Why the maker refuses this drive, or '' when it can be written."""
        if self.system:
            return "这是系统盘"
        if not self.removable:
            return "不是可移动磁盘"
        if not self.fat32:
            return "文件系统是 %s，车机只认 FAT32（请先自行格式化为 FAT32）" % (self.fs or "未知")
        return ""

    def title(self):
        gb = self.size / 1e9
        name = self.label or "无卷标"
        return "%s  %s  %s  %.1f GB" % (self.root.rstrip("\\/") or self.root, name, self.fs or "?", gb)


def list_drives(include_fixed=False):
    if sys.platform == "win32":
        drives = _windows()
    elif sys.platform == "darwin":
        drives = _macos()
    else:
        drives = _linux()
    return [d for d in drives if include_fixed or d.removable]


# -------------------------------------------------------------------------- Windows --

def _windows():
    import ctypes
    from ctypes import wintypes
    k32 = ctypes.windll.kernel32
    out = []
    sysdrive = os.environ.get("SystemDrive", "C:").upper().rstrip("\\") + "\\"
    mask = k32.GetLogicalDrives()
    for i in range(26):
        if not mask & (1 << i):
            continue
        root = "%s:\\" % chr(65 + i)
        dtype = k32.GetDriveTypeW(root)
        if dtype not in (2, 3):          # DRIVE_REMOVABLE, DRIVE_FIXED (USB disks often report fixed)
            continue
        label = ctypes.create_unicode_buffer(261)
        fsname = ctypes.create_unicode_buffer(261)
        serial = wintypes.DWORD()
        maxlen = wintypes.DWORD()
        flags = wintypes.DWORD()
        ok = k32.GetVolumeInformationW(root, label, 261, ctypes.byref(serial), ctypes.byref(maxlen),
                                       ctypes.byref(flags), fsname, 261)
        if not ok:
            continue                     # no medium in the slot
        free = ctypes.c_ulonglong()
        total = ctypes.c_ulonglong()
        k32.GetDiskFreeSpaceExW(root, ctypes.byref(free), ctypes.byref(total), None)
        out.append(Drive(root, label.value, fsname.value, total.value, free.value,
                         removable=(dtype == 2), system=(root.upper() == sysdrive)))
    return out


# ---------------------------------------------------------------------------- macOS --

def _macos():
    out = []
    base = "/Volumes"
    for name in sorted(os.listdir(base)) if os.path.isdir(base) else []:
        root = os.path.join(base, name)
        try:
            info = plistlib.loads(subprocess.run(["diskutil", "info", "-plist", root],
                                                 capture_output=True, timeout=10).stdout)
        except Exception:  # noqa: BLE001 - a volume diskutil cannot describe is skipped
            continue
        removable = bool(info.get("RemovableMedia") or info.get("Ejectable") or not info.get("Internal", True))
        fs = info.get("FilesystemName", "") or info.get("FilesystemType", "")
        if "FAT32" in fs.upper() or fs.lower() == "msdos":
            fs = "FAT32"
        st = os.statvfs(root)
        out.append(Drive(root, name, fs, st.f_blocks * st.f_frsize, st.f_bavail * st.f_frsize,
                         removable=removable, system=(root == "/")))
    return out


# ---------------------------------------------------------------------------- Linux --

def _linux():
    out = []
    try:
        mounts = open("/proc/mounts").read().splitlines()
    except OSError:
        return out
    for line in mounts:
        parts = line.split()
        if len(parts) < 3:
            continue
        dev, mnt, fs = parts[0], parts[1].replace("\\040", " "), parts[2]
        if not dev.startswith("/dev/"):
            continue
        disk = os.path.basename(dev).rstrip("0123456789")
        if disk.startswith("nvme") or disk.startswith("mmcblk"):
            disk = disk.rstrip("p")
        removable = open("/sys/block/%s/removable" % disk).read().strip() == "1" \
            if os.path.exists("/sys/block/%s/removable" % disk) else mnt.startswith(("/media/", "/run/media/"))
        st = os.statvfs(mnt)
        out.append(Drive(mnt, os.path.basename(mnt), "FAT32" if fs == "vfat" else fs,
                         st.f_blocks * st.f_frsize, st.f_bavail * st.f_frsize,
                         removable=removable, system=(mnt == "/")))
    return out
