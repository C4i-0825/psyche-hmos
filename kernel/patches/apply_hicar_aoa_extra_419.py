#!/usr/bin/env python3
"""Patch Linux 4.19 f_accessory.c to support Huawei HiCar wired AOA extra data:
  - Accepts ACCESSORY_SEND_STRING wIndex = 160 (0xA0) binary payload
  - Emits uevent ACCESSORY=SEND on /devices/virtual/misc/usb_accessory
  - Serves ioctl AOA_GET_EXTRA_DATA (_IOW('M', 0xC0, char[256])) returning payload length
"""
import sys
from pathlib import Path

path = Path(sys.argv[1])
src = path.read_text(encoding="utf-8")

if "AOA_GET_EXTRA_DATA" in src:
    print("Already patched:", path)
    sys.exit(0)

# 1. Add defines after #include <linux/usb/f_accessory.h>
target1 = "#include <linux/usb/f_accessory.h>\n"
assert target1 in src, "target1 not found"
src = src.replace(
    target1,
    target1
    + "\n#ifndef ACCESSORY_STRING_EXTRA_DATA\n"
    + "#define ACCESSORY_STRING_EXTRA_DATA 160\n"
    + "#endif\n"
    + "#ifndef AOA_GET_EXTRA_DATA\n"
    + "#define AOA_GET_EXTRA_DATA _IOW('M', 0xC0, char[256])\n"
    + "#endif\n",
    1,
)

# 2. Add fields to struct acc_dev
target2 = "\tchar serial[ACC_STRING_SIZE];\n"
assert target2 in src, "target2 not found"
src = src.replace(
    target2,
    target2
    + "\tchar extra_data[ACC_STRING_SIZE];\n"
    + "\tint extra_data_len;\n",
    1,
)

target2b = "\tstruct delayed_work start_work;\n"
assert target2b in src, "target2b not found"
src = src.replace(
    target2b,
    target2b + "\tstruct work_struct send_work;\n",
    1,
)

# 3. Cancel send_work alongside start_work
target3 = "\tcancel_delayed_work_sync(&dev->start_work);\n"
assert target3 in src, "target3 not found"
src = src.replace(
    target3,
    target3 + "\tcancel_work_sync(&dev->send_work);\n",
    1,
)

# 4. Handle ACCESSORY_STRING_EXTRA_DATA (160) in acc_complete_set_string
target4 = "\tcase ACCESSORY_STRING_SERIAL:\n\t\tstring_dest = dev->serial;\n\t\tbreak;\n\t}\n"
assert target4 in src, "target4 not found"
src = src.replace(
    target4,
    "\tcase ACCESSORY_STRING_SERIAL:\n"
    "\t\tstring_dest = dev->serial;\n"
    "\t\tbreak;\n"
    "\tcase ACCESSORY_STRING_EXTRA_DATA: {\n"
    "\t\tunsigned long flags;\n"
    "\t\tint copy_len = length;\n"
    "\t\tif (copy_len > ACC_STRING_SIZE)\n"
    "\t\t\tcopy_len = ACC_STRING_SIZE;\n"
    "\t\tspin_lock_irqsave(&dev->lock, flags);\n"
    "\t\tmemcpy(dev->extra_data, req->buf, copy_len);\n"
    "\t\tdev->extra_data_len = copy_len;\n"
    "\t\tspin_unlock_irqrestore(&dev->lock, flags);\n"
    "\t\tpr_info(\"f_accessory: received HiCar extra_data index %d len=%d\\n\",\n"
    "\t\t\tdev->string_index, copy_len);\n"
    "\t\tschedule_work(&dev->send_work);\n"
    "\t\treturn;\n"
    "\t}\n"
    "\t}\n",
    1,
)

# 5. Handle AOA_GET_EXTRA_DATA in acc_ioctl
target5 = "\tcase ACCESSORY_GET_AUDIO_MODE:\n\t\treturn dev->audio_mode;\n\t}\n"
assert target5 in src, "target5 not found"
src = src.replace(
    target5,
    "\tcase ACCESSORY_GET_AUDIO_MODE:\n"
    "\t\treturn dev->audio_mode;\n"
    "\tcase AOA_GET_EXTRA_DATA: {\n"
    "\t\tunsigned long flags;\n"
    "\t\tchar tmp[ACC_STRING_SIZE];\n"
    "\t\tint len;\n"
    "\t\tspin_lock_irqsave(&dev->lock, flags);\n"
    "\t\tlen = dev->extra_data_len;\n"
    "\t\tif (len > 0 && len <= ACC_STRING_SIZE)\n"
    "\t\t\tmemcpy(tmp, dev->extra_data, len);\n"
    "\t\tspin_unlock_irqrestore(&dev->lock, flags);\n"
    "\t\tif (len <= 0 || len > ACC_STRING_SIZE)\n"
    "\t\t\treturn -EINVAL;\n"
    "\t\tif (copy_to_user((void __user *)value, tmp, len))\n"
    "\t\t\treturn -EFAULT;\n"
    "\t\treturn len;\n"
    "\t}\n"
    "\t}\n",
    1,
)

# 6. Add acc_send_work right after acc_start_work
target6 = (
    "static void acc_start_work(struct work_struct *data)\n"
    "{\n"
    "\tchar *envp[2] = { \"ACCESSORY=START\", NULL };\n\n"
    "\tkobject_uevent_env(&acc_device.this_device->kobj, KOBJ_CHANGE, envp);\n"
    "}\n"
)
assert target6 in src, "target6 not found"
src = src.replace(
    target6,
    target6
    + "\nstatic void acc_send_work(struct work_struct *data)\n"
    + "{\n"
    + "\tchar *envp[2] = { \"ACCESSORY=SEND\", NULL };\n\n"
    + "\tkobject_uevent_env(&acc_device.this_device->kobj, KOBJ_CHANGE, envp);\n"
    + "}\n",
    1,
)

# 7. Init send_work alongside start_work
target7 = "\tINIT_DELAYED_WORK(&dev->start_work, acc_start_work);\n"
assert target7 in src, "target7 not found"
src = src.replace(
    target7,
    target7 + "\tINIT_WORK(&dev->send_work, acc_send_work);\n",
    1,
)

path.write_text(src, encoding="utf-8")
print("Patched successfully:", path)
