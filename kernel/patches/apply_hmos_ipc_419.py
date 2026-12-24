#!/usr/bin/env python3
"""
Surgically patch LineageOS SM8250 Linux 4.19 kernel source to add native
HarmonyOS NEXT IPC support:
  1. task_struct.hmos_token & hmos_ftoken (cleared on fork)
  2. Built-in /dev/access_token_id misc driver
  3. Binder token propagation + HMOS_BINDER_FEATURE_SET / HMOS_BINDER_GET_ACCESS_TOKEN ioctls
"""

import os
import shutil
import sys


def patch_file(path: str, replacements: list):
    text = open(path, "r", encoding="utf-8").read()
    for desc, anchor, insert, mode in replacements:
        if insert.strip() in text:
            print(f"  [skip] {os.path.basename(path)}: {desc} already applied")
            continue
        idx = text.find(anchor)
        if idx < 0:
            raise RuntimeError(f"Anchor not found in {path} for '{desc}': {anchor!r}")
        if mode == "after":
            pos = idx + len(anchor)
            text = text[:pos] + insert + text[pos:]
        elif mode == "before":
            text = text[:idx] + insert + text[idx:]
        elif mode == "replace":
            text = text[:idx] + insert + text[idx + len(anchor):]
        else:
            raise ValueError(mode)
        print(f"  [ok]   {os.path.basename(path)}: {desc}")
    open(path, "w", encoding="utf-8", newline="\n").write(text)


def main():
    if len(sys.argv) != 2:
        print(f"Usage: {sys.argv[0]} <kernel-src-dir>")
        sys.exit(1)
    kdir = sys.argv[1]
    script_dir = os.path.dirname(os.path.abspath(__file__))
    ipc_dir = os.path.normpath(os.path.join(script_dir, "..", "ipc"))

    print("1) Copying native access_tokenid driver into drivers/android/...")
    for fn in ("access_tokenid.c", "access_tokenid.h"):
        shutil.copy2(os.path.join(ipc_dir, fn), os.path.join(kdir, "drivers", "android", fn))

    print("2) Patching include/linux/sched.h (task_struct hmos_token / hmos_ftoken)...")
    patch_file(os.path.join(kdir, "include", "linux", "sched.h"), [
        (
            "add hmos_token/hmos_ftoken to task_struct",
            "\tpid_t\t\t\t\tpid;\n\tpid_t\t\t\t\ttgid;\n",
            "\tu64\t\t\t\thmos_token;\n\tu64\t\t\t\thmos_ftoken;\n",
            "after",
        ),
    ])

    print("3) Patching kernel/fork.c (clear hmos_ftoken on fork)...")
    patch_file(os.path.join(kdir, "kernel", "fork.c"), [
        (
            "reset child hmos_ftoken on dup_task_struct",
            "\tp->pid = pid_nr(pid);\n",
            "\tp->hmos_ftoken = 0;\n",
            "after",
        ),
    ])

    print("4) Patching drivers/android/Makefile...")
    patch_file(os.path.join(kdir, "drivers", "android", "Makefile"), [
        (
            "add access_tokenid.o",
            "obj-$(CONFIG_ANDROID_BINDER_IPC)\t+= binder.o binder_alloc.o\n",
            "obj-$(CONFIG_ANDROID_BINDER_IPC)\t+= access_tokenid.o\n"
            "CFLAGS_access_tokenid.o += -Wno-declaration-after-statement\n",
            "after",
        ),
    ])

    print("5) Patching drivers/android/binder.c (HMOS token propagation & ioctls)...")
    binder_c = os.path.join(kdir, "drivers", "android", "binder.c")
    text = open(binder_c, "r", encoding="utf-8").read()

    # In Linux 4.19, struct binder_thread and struct binder_transaction live directly in binder.c
    struct_file = binder_c

    hmos_defs = (
        "\n/* HarmonyOS NEXT Binder AccessToken extensions */\n"
        "struct hmos_access_token {\n"
        "\tu64 sender;\n"
        "\tu64 first;\n"
        "\tu64 reserved[2];\n"
        "};\n"
        "#define HMOS_BINDER_FEATURE_SET _IOWR('b', 30, u64)\n"
        "#define HMOS_BINDER_GET_ACCESS_TOKEN _IOWR('b', 31, struct hmos_access_token)\n"
    )

    patch_file(struct_file, [
        (
            "define hmos_access_token & ioctl macros",
            "struct binder_thread {\n",
            hmos_defs,
            "before",
        ),
        (
            "add hmos_tokens to binder_thread",
            "struct binder_thread {\n",
            "\tstruct hmos_access_token hmos_tokens;\n",
            "after",
        ),
        (
            "add hmos_sender_token/hmos_first_token/hmos_sender_pid to binder_transaction",
            "struct binder_transaction {\n",
            "\tu64 hmos_sender_token;\n\tu64 hmos_first_token;\n\tpid_t hmos_sender_pid;\n",
            "after",
        ),
    ])

    patch_file(binder_c, [
        (
            "capture sender tokens and oneway sender_pid in binder_transaction()",
            "\tt->sender_euid = task_euid(proc->tsk);\n",
            "\tt->hmos_sender_token = current->hmos_token;\n"
            "\tt->hmos_first_token = current->hmos_ftoken ? current->hmos_ftoken : current->hmos_token;\n"
            "\tt->hmos_sender_pid = proc->pid;\n",
            "after",
        ),
        (
            "deliver sender tokens and preserve oneway sender_pid in binder_thread_read()",
            "\t\ttrd->sender_euid = from_kuid(current_user_ns(), t->sender_euid);\n",
            "\t\tif (!trd->sender_pid)\n"
            "\t\t\ttrd->sender_pid = t->hmos_sender_pid;\n"
            "\t\tthread->hmos_tokens.sender = t->hmos_sender_token;\n"
            "\t\tthread->hmos_tokens.first = t->hmos_first_token;\n",
            "after",
        ),
        (
            "handle HMOS_BINDER_FEATURE_SET and HMOS_BINDER_GET_ACCESS_TOKEN in binder_ioctl()",
            "\tcase BINDER_VERSION: {\n",
            "\tcase HMOS_BINDER_FEATURE_SET: {\n"
            "\t\tu64 features = 1;\n"
            "\t\tif (copy_to_user(ubuf, &features, sizeof(features))) {\n"
            "\t\t\tret = -EFAULT;\n"
            "\t\t\tgoto err;\n"
            "\t\t}\n"
            "\t\tbreak;\n"
            "\t}\n"
            "\tcase HMOS_BINDER_GET_ACCESS_TOKEN:\n"
            "\t\tif (copy_to_user(ubuf, &thread->hmos_tokens, sizeof(thread->hmos_tokens))) {\n"
            "\t\t\tret = -EFAULT;\n"
            "\t\t\tgoto err;\n"
            "\t\t}\n"
            "\t\tbreak;\n",
            "before",
        ),
    ])

    print("6) Patching fs/erofs/inode.c (allow cross-block inline symlinks via page_symlink fallback)...")
    erofs_inode = os.path.join(kdir, "fs", "erofs", "inode.c")
    if os.path.exists(erofs_inode):
        patch_file(erofs_inode, [
            (
                "fallback to erofs_symlink_iops when inline symlink crosses page boundary",
                '\tif (m_pofs + inode->i_size > PAGE_SIZE) {\n'
                '\t\tkfree(lnk);\n'
                '\t\terofs_err(inode->i_sb,\n'
                '\t\t\t  "inline data cross block boundary @ nid %llu",\n'
                '\t\t\t  vi->nid);\n'
                '\t\tDBG_BUGON(1);\n'
                '\t\treturn -EFSCORRUPTED;\n'
                '\t}\n',
                '\tif (m_pofs + inode->i_size > PAGE_SIZE) {\n'
                '\t\tkfree(lnk);\n'
                '\t\tinode->i_op = &erofs_symlink_iops;\n'
                '\t\treturn 0;\n'
                '\t}\n',
                "replace",
            ),
        ])

    print("7) Patching drivers/dma-buf/dma-buf.c (fix LineageOS 4.19 double spin_lock(&dmabuf->name_lock) deadlock)...")
    dmabuf_c = os.path.join(kdir, "drivers", "dma-buf", "dma-buf.c")
    if os.path.exists(dmabuf_c):
        patch_file(dmabuf_c, [
            (
                "remove duplicate spin_lock(&dmabuf->name_lock) in dma_buf_set_name()",
                '\tmutex_lock(&dmabuf->lock);\n'
                '\tspin_lock(&dmabuf->name_lock);\n'
                '\tif (!list_empty(&dmabuf->attachments)) {\n'
                '\t\tret = -EBUSY;\n'
                '\t\tkfree(name);\n'
                '\t\tgoto out_unlock;\n'
                '\t}\n'
                '\tspin_lock(&dmabuf->name_lock);\n'
                '\tkfree(dmabuf->name);\n'
                '\tdmabuf->name = name;\n'
                '\tspin_unlock(&dmabuf->name_lock);\n'
                '\n'
                'out_unlock:\n'
                '\tspin_unlock(&dmabuf->name_lock);\n'
                '\tmutex_unlock(&dmabuf->lock);\n',
                '\tmutex_lock(&dmabuf->lock);\n'
                '\tif (!list_empty(&dmabuf->attachments)) {\n'
                '\t\tret = -EBUSY;\n'
                '\t\tkfree(name);\n'
                '\t\tgoto out_unlock;\n'
                '\t}\n'
                '\tspin_lock(&dmabuf->name_lock);\n'
                '\tkfree(dmabuf->name);\n'
                '\tdmabuf->name = name;\n'
                '\tspin_unlock(&dmabuf->name_lock);\n'
                '\n'
                'out_unlock:\n'
                '\tmutex_unlock(&dmabuf->lock);\n',
                "replace",
            ),
        ])

    print("8) Patching drivers/net/wireless/cnss2/qmi.c (single-client QMI mode without Android cnss-daemon)...")
    cnss_qmi_c = os.path.join(kdir, "drivers", "net", "wireless", "cnss2", "qmi.c")
    if os.path.exists(cnss_qmi_c):
        patch_file(cnss_qmi_c, [
            (
                "force req->num_clients = 1 so QCA6390 firmware proceeds without cnss-daemon",
                '\tif (test_bit(ENABLE_DAEMON_SUPPORT,\n'
                '\t\t     &plat_priv->ctrl_params.quirks))\n'
                '\t\treq->num_clients = 2;\n'
                '\telse\n'
                '\t\treq->num_clients = 1;\n',
                '\t/* psyche-hmos: no Android cnss-daemon; use single-client QMI mode */\n'
                '\treq->num_clients = 1;\n',
                "replace",
            ),
        ])

    print("All HarmonyOS NEXT 4.19 IPC, EROFS, dma-buf & cnss2 patches applied successfully!")


if __name__ == "__main__":
    main()
