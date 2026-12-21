// SPDX-License-Identifier: GPL-2.0
/*
 * Native 4.19 built-in /dev/access_token_id driver for Xiaomi 12X (psyche)
 * Derived from OpenHarmony / Huawei access_tokenid.c, storing token/ftoken
 * directly in task_struct (non-GKI 4.19 kernel).
 */

#define pr_fmt(fmt) "access_token_id: " fmt

#include <linux/cred.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/rwlock.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "access_tokenid.h"

#define NWEBSPAWN_UID KUIDT_INIT(3081)
#define ACCESS_TOKEN_UID KUIDT_INIT(3020)
#define MAX_NODE_NUM 500
#define UINT32_T_BITS 32

static DEFINE_RWLOCK(token_rwlock);
static struct kmem_cache *g_cache;
static struct token_perm_node *g_token_perm_root;
static size_t g_total_node_num;

static int access_tokenid_get_tokenid(struct file *file, void __user *uarg)
{
	u64 token = current->hmos_token;
	return copy_to_user(uarg, &token, sizeof(token)) ? -EFAULT : 0;
}

static bool check_permission_for_set_tokenid(struct file *file, unsigned long long tokenid)
{
	kuid_t uid = current_uid();
	struct inode *inode = file->f_inode;
	access_tokenid_inner *tokenid_inner = (access_tokenid_inner *)&tokenid;

	if (inode == NULL)
		return false;

	if (uid_eq(uid, GLOBAL_ROOT_UID) || uid_eq(uid, inode->i_uid))
		return true;
	if (uid_eq(uid, NWEBSPAWN_UID) && (tokenid_inner->render_flag == 1))
		return true;

	return false;
}

static int access_tokenid_set_tokenid(struct file *file, void __user *uarg)
{
	unsigned long long tmp = 0;

	if (copy_from_user(&tmp, uarg, sizeof(tmp)))
		return -EFAULT;
	if (!check_permission_for_set_tokenid(file, tmp))
		return -EPERM;

	current->hmos_token = tmp;
	return 0;
}

static bool check_permission_for_ftokenid(struct file *file)
{
	int i;
	struct group_info *group_info;
	kuid_t uid = current_uid();
	struct inode *inode = file->f_inode;

	if (inode == NULL)
		return false;
	if (uid_eq(uid, GLOBAL_ROOT_UID))
		return true;

	group_info = get_current_groups();
	for (i = 0; i < group_info->ngroups; i++) {
		kgid_t gid = group_info->gid[i];
		if (gid_eq(gid, inode->i_gid)) {
			put_group_info(group_info);
			return true;
		}
	}
	put_group_info(group_info);
	return false;
}

static int access_tokenid_get_ftokenid(struct file *file, void __user *uarg)
{
	u64 token;
	if (!check_permission_for_ftokenid(file))
		return -EPERM;
	token = current->hmos_ftoken;
	return copy_to_user(uarg, &token, sizeof(token)) ? -EFAULT : 0;
}

static int access_tokenid_set_ftokenid(struct file *file, void __user *uarg)
{
	unsigned long long tmp = 0;

	if (!check_permission_for_ftokenid(file))
		return -EPERM;
	if (copy_from_user(&tmp, uarg, sizeof(tmp)))
		return -EFAULT;

	current->hmos_ftoken = tmp;
	return 0;
}

static bool check_permission_for_set_token_permission(void)
{
	kuid_t uid = current_uid();
	return uid_eq(uid, ACCESS_TOKEN_UID) || uid_eq(uid, GLOBAL_ROOT_UID);
}

static void add_node_to_left_tree_tail(struct token_perm_node *root_node, struct token_perm_node *node)
{
	struct token_perm_node *current_node = root_node;
	if (!root_node || !node)
		return;
	while (true) {
		if (!current_node->left) {
			current_node->left = node;
			break;
		}
		current_node = current_node->left;
	}
}

static void find_node_by_token(struct token_perm_node *root_node, uint32_t token,
	struct token_perm_node **target_node, struct token_perm_node **parent_node)
{
	struct token_perm_node *current_node = root_node;
	*target_node = NULL;
	*parent_node = NULL;
	while (current_node != NULL) {
		if (current_node->perm_data.token == token) {
			*target_node = current_node;
			break;
		}
		*parent_node = current_node;
		if (current_node->perm_data.token > token)
			current_node = current_node->left;
		else
			current_node = current_node->right;
	}
}

static int add_node_to_tree(struct token_perm_node **root_node, struct token_perm_node *node)
{
	struct token_perm_node *target_node = NULL;
	struct token_perm_node *parent_node = NULL;

	if (!root_node)
		return -EINVAL;
	find_node_by_token(*root_node, node->perm_data.token, &target_node, &parent_node);
	if (target_node != NULL) {
		target_node->perm_data = node->perm_data;
		return 0;
	}
	if (g_total_node_num >= MAX_NODE_NUM)
		return -EDQUOT;
	if (parent_node == NULL)
		*root_node = node;
	else if (parent_node->perm_data.token > node->perm_data.token)
		parent_node->left = node;
	else
		parent_node->right = node;
	g_total_node_num++;
	return 1;
}

static struct token_perm_node *remove_node_by_token(struct token_perm_node **root_node, uint32_t token)
{
	struct token_perm_node *target_node = NULL;
	struct token_perm_node *parent_node = NULL;
	struct token_perm_node **new_node_addr = NULL;

	if (!root_node)
		return NULL;
	find_node_by_token(*root_node, token, &target_node, &parent_node);
	if (!target_node)
		return NULL;
	if (!parent_node)
		new_node_addr = root_node;
	else if (parent_node->perm_data.token > token)
		new_node_addr = &(parent_node->left);
	else
		new_node_addr = &(parent_node->right);

	if (target_node->right != NULL) {
		*new_node_addr = target_node->right;
		add_node_to_left_tree_tail(target_node->right, target_node->left);
	} else {
		*new_node_addr = target_node->left;
	}
	g_total_node_num--;
	return target_node;
}

static int access_tokenid_add_permission(struct file *file, void __user *uarg)
{
	struct token_perm_node *node;
	int ret;

	if (!check_permission_for_set_token_permission())
		return -EPERM;
	node = kmem_cache_zalloc(g_cache, GFP_KERNEL);
	if (!node)
		return -ENOMEM;
	if (copy_from_user(&(node->perm_data), uarg, sizeof(ioctl_add_perm_data))) {
		kmem_cache_free(g_cache, node);
		return -EFAULT;
	}
	write_lock(&token_rwlock);
	ret = add_node_to_tree(&g_token_perm_root, node);
	write_unlock(&token_rwlock);
	if (ret <= 0) {
		kmem_cache_free(g_cache, node);
		return ret;
	}
	return 0;
}

static int access_tokenid_remove_permission(struct file *file, void __user *uarg)
{
	uint32_t token = 0;
	struct token_perm_node *target_node;

	if (!check_permission_for_set_token_permission())
		return -EPERM;
	if (copy_from_user(&token, uarg, sizeof(token)))
		return -EFAULT;
	write_lock(&token_rwlock);
	target_node = remove_node_by_token(&g_token_perm_root, token);
	if (target_node != NULL)
		kmem_cache_free(g_cache, target_node);
	write_unlock(&token_rwlock);
	return 0;
}

static int access_tokenid_set_permission(struct file *file, void __user *uarg)
{
	ioctl_set_get_perm_data set_perm_data;
	struct token_perm_node *target_node = NULL;
	struct token_perm_node *parent_node = NULL;
	uint32_t idx, bit_idx;

	if (!check_permission_for_set_token_permission())
		return -EPERM;
	if (copy_from_user(&set_perm_data, uarg, sizeof(set_perm_data)))
		return -EFAULT;
	idx = set_perm_data.op_code / UINT32_T_BITS;
	if (idx >= MAX_PERM_GROUP_NUM)
		return -EINVAL;

	write_lock(&token_rwlock);
	find_node_by_token(g_token_perm_root, set_perm_data.token, &target_node, &parent_node);
	if (!target_node) {
		write_unlock(&token_rwlock);
		return -ENODATA;
	}
	bit_idx = set_perm_data.op_code % UINT32_T_BITS;
	if (set_perm_data.is_granted)
		target_node->perm_data.perm[idx] |= (uint32_t)0x01 << bit_idx;
	else
		target_node->perm_data.perm[idx] &= ~((uint32_t)0x01 << bit_idx);
	write_unlock(&token_rwlock);
	return 0;
}

static int access_tokenid_get_permission(struct file *file, void __user *uarg)
{
	ioctl_set_get_perm_data get_perm_data;
	struct token_perm_node *target_node = NULL;
	struct token_perm_node *parent_node = NULL;
	uint32_t idx, bit_idx;
	int ret;

	if (copy_from_user(&get_perm_data, uarg, sizeof(get_perm_data)))
		return -EFAULT;
	idx = get_perm_data.op_code / UINT32_T_BITS;
	if (idx >= MAX_PERM_GROUP_NUM)
		return -EINVAL;

	read_lock(&token_rwlock);
	find_node_by_token(g_token_perm_root, get_perm_data.token, &target_node, &parent_node);
	if (!target_node) {
		read_unlock(&token_rwlock);
		return -ENODATA;
	}
	bit_idx = get_perm_data.op_code % UINT32_T_BITS;
	ret = (target_node->perm_data.perm[idx] & ((uint32_t)0x01 << bit_idx)) >> bit_idx;
	read_unlock(&token_rwlock);
	return ret;
}

static long access_tokenid_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;

	if (!uarg)
		return -EINVAL;
	switch (cmd) {
	case ACCESS_TOKENID_GET_TOKENID:
		return access_tokenid_get_tokenid(file, uarg);
	case ACCESS_TOKENID_SET_TOKENID:
		return access_tokenid_set_tokenid(file, uarg);
	case ACCESS_TOKENID_GET_FTOKENID:
		return access_tokenid_get_ftokenid(file, uarg);
	case ACCESS_TOKENID_SET_FTOKENID:
		return access_tokenid_set_ftokenid(file, uarg);
	case ACCESS_TOKENID_ADD_PERMISSIONS:
		return access_tokenid_add_permission(file, uarg);
	case ACCESS_TOKENID_REMOVE_PERMISSIONS:
		return access_tokenid_remove_permission(file, uarg);
	case ACCESS_TOKENID_GET_PERMISSION:
		return access_tokenid_get_permission(file, uarg);
	case ACCESS_TOKENID_SET_PERMISSION:
		return access_tokenid_set_permission(file, uarg);
	default:
		return -EOPNOTSUPP;
	}
}

static const struct file_operations access_tokenid_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = access_tokenid_ioctl,
	.compat_ioctl = access_tokenid_ioctl,
};

static struct miscdevice access_tokenid_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "access_token_id",
	.fops = &access_tokenid_fops,
	.mode = 0666,
};

static int __init psyche_token_device_init(void)
{
	int err = misc_register(&access_tokenid_device);
	if (err < 0) {
		pr_err("access_tokenid register failed: %d\n", err);
		return err;
	}
	g_cache = kmem_cache_create("access_token_node", sizeof(struct token_perm_node), 0, SLAB_HWCACHE_ALIGN, NULL);
	if (!g_cache) {
		misc_deregister(&access_tokenid_device);
		return -ENOMEM;
	}
	pr_info("psyche native /dev/access_token_id initialized\n");
	return 0;
}

device_initcall(psyche_token_device_init);
