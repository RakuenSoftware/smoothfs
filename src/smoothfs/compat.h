/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * smoothfs - kernel-version compatibility shims.
 *
 * Single source of truth for every API that drifts between kernel
 * versions we care about. The rest of the module includes this and
 * uses the smoothfs_compat_*() helpers; no other file should contain
 * `#if LINUX_VERSION_CODE`.
 *
 * --------------------------------------------------------------------
 *  How to bump the kernel floor (e.g. from 6.18 LTS to 7.x)
 * --------------------------------------------------------------------
 *
 *  1. Bump SMOOTHFS_KERNEL_FLOOR_MAJOR / _MINOR to the new floor.
 *     The compile-time check at the bottom of this header rejects
 *     older kernels with a clear #error.
 *
 *  2. For each existing shim below: if the new floor makes the
 *     pre-shim compatibility branch dead, delete it. (Don't leave
 *     dead branches around — they make the next bump harder.)
 *
 *  3. For each NEW kernel API we want to adopt that exists from the
 *     new floor onward: add a #if LINUX_VERSION_CODE >= KERNEL_VERSION
 *     branch HERE. Add the shim, expose it as smoothfs_compat_*(),
 *     and let the call site use the helper unconditionally.
 *
 *  4. Update src/smoothfs/dkms.conf BUILD_EXCLUSIVE_KERNEL to match
 *     the new floor regex.
 *
 *  5. Update docs/proposals/completed/smoothfs-stacked-tiering.md
 *     §Implementation Status with the floor bump.
 *
 *  6. Smoke test on the test server, then commit.
 *
 * The point: bumping floors is a header edit + dead-branch sweep,
 * not a tour of every .c file.
 */

#ifndef _SMOOTHFS_COMPAT_H
#define _SMOOTHFS_COMPAT_H

#include <linux/version.h>

#define SMOOTHFS_KERNEL_FLOOR_MAJOR  6
#define SMOOTHFS_KERNEL_FLOOR_MINOR  18

#define SMOOTHFS_KERNEL_FLOOR \
	KERNEL_VERSION(SMOOTHFS_KERNEL_FLOOR_MAJOR, \
		       SMOOTHFS_KERNEL_FLOOR_MINOR, 0)

#if LINUX_VERSION_CODE < SMOOTHFS_KERNEL_FLOOR
#error "smoothfs requires a newer kernel — see compat.h for the floor pin"
#endif

#include <linux/fs.h>
#include <linux/file.h>
#include <linux/uio.h>
#include <linux/mm.h>
#include <linux/dcache.h>
#include <linux/namei.h>
#include <linux/filelock.h>

/* ---------- const smoothfs_idmap_t * (7.4+) ----------
 * Linux 7.4 made smoothfs_idmap_t * const across VFS inode/xattr/ACL
 * callbacks and nop_mnt_idmap. Using smoothfs_idmap_t keeps every .c file
 * free of #if LINUX_VERSION_CODE while compiling cleanly on both <7.4 and 7.4+.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 4, 0)
typedef const struct mnt_idmap smoothfs_idmap_t;
#else
typedef struct mnt_idmap smoothfs_idmap_t;
#endif

/* ---------- inode_operations->create signature (7.3+) ----------
 * Linux 7.3 removed the trailing `bool excl` parameter from
 * inode_operations->create(). Use SMOOTHFS_COMPAT_CREATE_WRAPPER so
 * inode.c stays free of #if LINUX_VERSION_CODE.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 3, 0)
#define SMOOTHFS_COMPAT_CREATE_WRAPPER(fn, inner_fn)			\
static int fn(smoothfs_idmap_t *idmap, struct inode *dir,		\
	      struct dentry *dentry, umode_t mode)			\
{									\
	const struct cred *old =					\
		override_creds(SMOOTHFS_SB(dir->i_sb)->creator_cred);	\
	int err = inner_fn(idmap, dir, dentry, mode, false);		\
	revert_creds(old);						\
	return err;							\
}
#else
#define SMOOTHFS_COMPAT_CREATE_WRAPPER(fn, inner_fn)			\
static int fn(smoothfs_idmap_t *idmap, struct inode *dir,		\
	      struct dentry *dentry, umode_t mode, bool excl)		\
{									\
	const struct cred *old =					\
		override_creds(SMOOTHFS_SB(dir->i_sb)->creator_cred);	\
	int err = inner_fn(idmap, dir, dentry, mode, excl);		\
	revert_creds(old);						\
	return err;							\
}
#endif

/* ---------- dentry-op installation ----------
 * 6.18: set_default_d_op(sb, ops)
 * pre-6.18: sb->s_d_op = ops
 *
 * Floor is 6.18, so the pre-6.18 branch is dead. Kept conditional in
 * spirit: when we bump past 6.18 and a new install pattern lands,
 * this is where it goes.
 */
static inline void smoothfs_compat_set_dentry_ops(struct super_block *sb,
						  const struct dentry_operations *ops)
{
	set_default_d_op(sb, ops);
}

/* ---------- read_iter / write_iter dispatch ----------
 * 6.12+: vfs_iter_read / vfs_iter_write are the exported helpers.
 * Old call_read_iter / call_write_iter were inline helpers in fs.h
 * and were removed before our floor. Floor is 6.18, so vfs_iter_*
 * is the only path.
 */
static inline ssize_t smoothfs_compat_read_iter(struct file *lower,
						loff_t *ppos,
						struct iov_iter *to)
{
	return vfs_iter_read(lower, to, ppos, 0);
}

static inline ssize_t smoothfs_compat_write_iter(struct file *lower,
						 loff_t *ppos,
						 struct iov_iter *from)
{
	return vfs_iter_write(lower, from, ppos, 0);
}

/* ---------- lookup_one ----------
 * 6.18: lookup_one(idmap, qstr, parent)
 * pre-6.18: lookup_one_len(name, parent, len)
 *
 * IMPORTANT: lookup_one internally calls lookup_noperm_common which
 * OVERWRITES qname->hash via full_name_hash(base, ...). If the caller
 * passes the qstr that lives inside a dentry (e.g. &dentry->d_name),
 * that mutation corrupts the dentry's hash for the UPPER parent and
 * the VFS's __d_lookup_rcu will never find the cached dentry on the
 * next path walk — every stat would then trigger a full lookup and
 * the dcache bucket accumulates aliases. Work around by copying into
 * a local qstr; lookup_one may scribble on that local copy without
 * touching the caller's dentry.
 */
static inline struct dentry *
smoothfs_compat_lookup(smoothfs_idmap_t *idmap, const struct qstr *name,
		       struct dentry *parent)
{
	struct qstr local = { .name = name->name, .len = name->len,
			      .hash = name->hash };

	return lookup_one(idmap, &local, parent);
}

static inline int
smoothfs_compat_create(smoothfs_idmap_t *idmap, struct inode *dir,
		       struct dentry *dentry, umode_t mode, bool excl)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0)
	return vfs_create(idmap, dentry, mode, NULL);
#else
	return vfs_create(idmap, dir, dentry, mode, excl);
#endif
}

/* ---------- vfs_mkdir return type / args ----------
 * 6.19 (Debian 13 backports): returns struct dentry * and takes
 * a delegated_inode * out-param.
 * 6.18 baseline: returns struct dentry * with no delegated inode.
 *
 * Helper does the now-canonical "may-replace-dentry" dance: returns
 * the dentry the caller should use (either input or replacement),
 * or ERR_PTR on failure. vfs_mkdir() consumes the original on replacement
 * or error. Starting with 6.19 it also unlocks the parent on error; this
 * helper supplies that unlock on 6.18 to keep one caller contract. Callers
 * must not dput the original on replacement/error, or unlock on error.
 */
static inline struct dentry *
smoothfs_compat_mkdir(smoothfs_idmap_t *idmap, struct inode *dir,
		      struct dentry *dentry, umode_t mode)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0)
	struct delegated_inode delegated = { 0 };
	struct dentry *new_d = vfs_mkdir(idmap, dir, dentry, mode, &delegated);
#else
	struct dentry *new_d = vfs_mkdir(idmap, dir, dentry, mode);
#endif

	/* Normalize mkdir's error contract: the child is consumed and the parent
	 * unlocked. v6.18 consumes only the child; v6.19+ also calls end_creating.
	 * Success always leaves the caller's parent lock held.
	 */
	if (IS_ERR(new_d)) {
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 19, 0)
		inode_unlock(dir);
#endif
		return new_d;
	}
	if (new_d && new_d != dentry)
		return new_d;
	return dentry;
}

static inline int
smoothfs_compat_mknod(smoothfs_idmap_t *idmap, struct inode *dir,
		      struct dentry *dentry, umode_t mode, dev_t rdev)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0)
	return vfs_mknod(idmap, dir, dentry, mode, rdev, NULL);
#else
	return vfs_mknod(idmap, dir, dentry, mode, rdev);
#endif
}

static inline int
smoothfs_compat_symlink(smoothfs_idmap_t *idmap, struct inode *dir,
			struct dentry *dentry, const char *symname)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0)
	return vfs_symlink(idmap, dir, dentry, symname, NULL);
#else
	return vfs_symlink(idmap, dir, dentry, symname);
#endif
}

static inline int
smoothfs_compat_rmdir(smoothfs_idmap_t *idmap, struct inode *dir,
		      struct dentry *dentry)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0)
	return vfs_rmdir(idmap, dir, dentry, NULL);
#else
	return vfs_rmdir(idmap, dir, dentry);
#endif
}

/*
 * Return the dentry to hand to vfs_unlink/vfs_rmdir, with the parent locked.
 *
 * The caller's `child` comes from a smoothfs dentry's d_fsdata and may be
 * stale: unhashed, or naming an entry that is no longer in this directory.
 * Handing such a dentry to vfs_unlink is not a recoverable error. XFS starts
 * a transaction, xfs_dir_remove_child() fails once the transaction is already
 * dirty, and xfs_trans_cancel() responds by force-shutting down the whole
 * filesystem (SHUTDOWN_CORRUPT_INCORE). Every mount on that device then
 * returns EIO until it is unmounted. Observed 2026-08-16 via smoothfs_unlink.
 *
 * So re-look-up the name under the lock we now hold and unlink *that* dentry,
 * the way overlayfs does. A caller that passes child->d_parent as `parent`
 * makes the identity check below trivially true, which is why the lookup is
 * the load-bearing part and the check is not.
 *
 * Returns -ENOENT when the entry is already gone or now refers to a different
 * inode: there is nothing of ours left to remove.
 */
static inline struct dentry *
smoothfs_compat_start_removing(struct dentry *parent, struct dentry *child,
			       struct inode **locked_dir)
{
	struct inode *dir = d_inode(parent);
	struct dentry *fresh;

	*locked_dir = dir;
	inode_lock(dir);
	if (child->d_parent != parent) {
		inode_unlock(dir);
		*locked_dir = NULL;
		return ERR_PTR(-EINVAL);
	}

	fresh = smoothfs_compat_lookup(&nop_mnt_idmap, &child->d_name, parent);
	if (IS_ERR(fresh)) {
		inode_unlock(dir);
		*locked_dir = NULL;
		return fresh;
	}
	if (d_really_is_negative(fresh) || d_inode(fresh) != d_inode(child)) {
		dput(fresh);
		inode_unlock(dir);
		*locked_dir = NULL;
		return ERR_PTR(-ENOENT);
	}
	return fresh;
}

static inline void
smoothfs_compat_end_removing(struct dentry *child, struct inode *locked_dir)
{
	if (!IS_ERR(child))
		dput(child);
	if (locked_dir)
		inode_unlock(locked_dir);
}

/* ---------- inode alias list ----------
 * The union in struct dentry that holds d_alias was named `d_u` up to 7.0 and
 * is anonymous from 7.1, so `dentry->d_u.d_alias` stops compiling there with
 * "struct dentry has no member named 'd_u'". 7.1 also added a for_each_alias()
 * macro to dcache.h for exactly this reason, so key off the macro rather than a
 * version number: a kernel that hides the member provides the accessor.
 *
 * inode->i_lock must be held across the walk, which is what upstream's own
 * comment on for_each_alias() says.
 */
#ifdef for_each_alias
#define smoothfs_for_each_alias(pos, inode) for_each_alias(pos, inode)
#else
#define smoothfs_for_each_alias(pos, inode) \
	hlist_for_each_entry(pos, &(inode)->i_dentry, d_u.d_alias)
#endif

/* ---------- d_revalidate signature ----------
 * 6.18: int (*d_revalidate)(struct inode *parent_dir,
 *                            const struct qstr *name,
 *                            struct dentry *dentry,
 *                            unsigned int flags)
 * pre-6.18: int (*d_revalidate)(struct dentry *, unsigned int)
 *
 * Callers stash the new-style signature; this helper translates
 * for any lower whose ops still use the old-style. With floor 6.18,
 * lowers also have the new shape, so this is just a forward.
 */
static inline int
smoothfs_compat_lower_d_revalidate(const struct dentry_operations *lower_ops,
				   struct inode *lower_dir,
				   const struct qstr *name,
				   struct dentry *lower,
				   unsigned int flags)
{
	if (!lower_ops || !lower_ops->d_revalidate)
		return 1;
	return lower_ops->d_revalidate(lower_dir, name, lower, flags);
}

/* ---------- renamedata ----------
 * 6.18: { mnt_idmap, old_parent, old_dentry, new_parent, new_dentry,
 *         delegated_inode, flags }
 * pre-6.18: { old_mnt_idmap, old_dir, old_dentry, new_mnt_idmap,
 *              new_dir, new_dentry, ... }
 *
 * Helper assembles a renamedata for the current kernel.
 */
static inline void
smoothfs_compat_init_renamedata(struct renamedata *rd,
				smoothfs_idmap_t *idmap,
				struct dentry *old_parent,
				struct dentry *old_dentry,
				struct dentry *new_parent,
				struct dentry *new_dentry,
				unsigned int flags)
{
	memset(rd, 0, sizeof(*rd));
	rd->mnt_idmap  = idmap;
	rd->old_parent = old_parent;
	rd->old_dentry = old_dentry;
	rd->new_parent = new_parent;
	rd->new_dentry = new_dentry;
	rd->flags      = flags;
}

/* ---------- rename: lock + lookup + vfs_rename + unlock ----------
 * 6.19 (directory-locking rework, the same series that changed vfs_create/
 * vfs_mkdir above): lock_rename()/unlock_rename() became module-internal
 * (static in fs/namei.c), and callers move to start_renaming()/end_renaming(),
 * which lock the parents, look up the two child names, validate the trap
 * (ancestor) relationship and fill @rd; the caller then runs vfs_rename() and
 * end_renaming() to unlock + drop refs.
 * pre-6.19 (down to our 6.18 floor): the classic lock_rename() + lookup_one()
 * + vfs_rename() + unlock_rename() dance.
 *
 * Renames @o_name under @old_parent to @n_name under @new_parent as a plain
 * replace-if-exists (flags = 0), matching smoothfs's per-tier movement rename.
 * A missing source is a no-op success (the file already moved/vanished on this
 * tier), preserving the pre-rework behaviour. Returns 0 or a negative errno.
 */
static inline int
smoothfs_compat_rename(smoothfs_idmap_t *idmap,
		       struct dentry *old_parent, const char *o_name,
		       struct dentry *new_parent, const char *n_name)
{
	struct qstr oq = (struct qstr)QSTR_INIT(o_name, strlen(o_name));
	struct qstr nq = (struct qstr)QSTR_INIT(n_name, strlen(n_name));
	struct renamedata rd;
	int err;

	memset(&rd, 0, sizeof(rd));
	rd.mnt_idmap  = idmap;
	rd.old_parent = old_parent;
	rd.new_parent = new_parent;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0)
	/* start_renaming() locks the parents, looks up both names and fills
	 * rd.old_dentry/new_dentry (+ takes an old_parent ref). It reports a
	 * missing source as -ENOENT or as a negative rd.old_dentry depending on
	 * the lookup; treat both as the no-op success the old path returned. */
	err = start_renaming(&rd, 0, &oq, &nq);
	if (err == -ENOENT)
		return 0;
	if (err)
		return err;
	if (d_really_is_negative(rd.old_dentry)) {
		end_renaming(&rd);
		return 0;
	}
	err = vfs_rename(&rd);
	end_renaming(&rd);
	return err;
#else
	{
		struct dentry *trap, *old_d = NULL, *new_d = NULL;

		trap = lock_rename(old_parent, new_parent);
		if (IS_ERR(trap))
			return PTR_ERR(trap);

		old_d = smoothfs_compat_lookup(idmap, &oq, old_parent);
		if (IS_ERR(old_d)) {
			err = PTR_ERR(old_d);
			old_d = NULL;
			goto unlock;
		}
		if (d_really_is_negative(old_d)) {
			err = 0;
			goto unlock;
		}
		new_d = smoothfs_compat_lookup(idmap, &nq, new_parent);
		if (IS_ERR(new_d)) {
			err = PTR_ERR(new_d);
			new_d = NULL;
			goto unlock;
		}
		if (trap == old_d || trap == new_d) {
			err = -EINVAL;
			goto unlock;
		}

		rd.old_parent = dget(old_parent);
		rd.old_dentry = dget(old_d);
		rd.new_parent = new_parent;
		rd.new_dentry = dget(new_d);
		err = vfs_rename(&rd);
		dput(rd.old_dentry);
		dput(rd.new_dentry);
		dput(rd.old_parent);
unlock:
		unlock_rename(old_parent, new_parent);
		if (old_d)
			dput(old_d);
		if (new_d)
			dput(new_d);
		return err;
	}
#endif
}

/* ---------- rename when the old child dentry is already held ----------
 * The ->rename inode op already has the source's lower dentry, so it locks
 * with lock_rename_child(old_dentry, new_parent) rather than by parent pair.
 * 6.19 folded that (plus the target lookup and the trap/unhashed/NOREPLACE
 * validation) into start_renaming_two_dentries() (target already resolved) /
 * start_renaming_dentry() (target looked up by name), paired with
 * end_renaming(); pre-6.19 open-codes the same sequence.
 *
 * smoothfs_compat_start_rename: caller pre-sets rd->mnt_idmap, rd->new_parent,
 * rd->old_parent (for the "source moved" recheck) and rd->flags. Pass a
 * non-NULL @new_dentry when the target is already resolved, else @new_name is
 * looked up under rd->new_parent. On success returns 0 with the parents locked
 * and rd->old_dentry / rd->new_dentry / rd->old_parent populated as owned refs
 * (release with smoothfs_compat_finish_rename after vfs_rename); on error
 * returns a negative errno with nothing left locked.
 */
static inline int
smoothfs_compat_start_rename(struct renamedata *rd, struct dentry *old_dentry,
			     struct dentry *new_dentry, const struct qstr *new_name)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0)
	if (new_dentry)
		return start_renaming_two_dentries(rd, old_dentry, new_dentry);
	{
		struct qstr local = { .name = new_name->name, .len = new_name->len,
				      .hash = new_name->hash };
		return start_renaming_dentry(rd, 0, old_dentry, &local);
	}
#else
	struct dentry *trap, *new_d;
	int err;

	trap = lock_rename_child(old_dentry, rd->new_parent);
	if (IS_ERR(trap))
		return PTR_ERR(trap);

	if (new_dentry) {
		new_d = new_dentry;
	} else {
		new_d = smoothfs_compat_lookup(rd->mnt_idmap, new_name,
					       rd->new_parent);
		if (IS_ERR(new_d)) {
			err = PTR_ERR(new_d);
			goto unlock;
		}
	}

	err = -EINVAL;
	if (d_unhashed(old_dentry) ||
	    (rd->old_parent && rd->old_parent != old_dentry->d_parent))
		goto put_new;
	if (d_unhashed(new_d) || rd->new_parent != new_d->d_parent)
		goto put_new;
	if (old_dentry == trap)
		goto put_new;
	if (new_d == trap) {
		err = (rd->flags & RENAME_EXCHANGE) ? -EINVAL : -ENOTEMPTY;
		goto put_new;
	}
	err = -EEXIST;
	if (d_is_positive(new_d) && (rd->flags & RENAME_NOREPLACE))
		goto put_new;

	rd->old_dentry = dget(old_dentry);
	rd->new_dentry = dget(new_d);
	rd->old_parent = dget(old_dentry->d_parent);
	if (!new_dentry)
		dput(new_d);	/* our lookup ref; rd took its own dget above */
	return 0;

put_new:
	if (!new_dentry)
		dput(new_d);
unlock:
	unlock_rename(old_dentry->d_parent, rd->new_parent);
	return err;
#endif
}

static inline void smoothfs_compat_finish_rename(struct renamedata *rd)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0)
	end_renaming(rd);
#else
	unlock_rename(rd->old_parent, rd->new_parent);
	dput(rd->old_dentry);
	dput(rd->new_dentry);
	dput(rd->old_parent);
#endif
}

/* ---------- inode state access ----------
 * 6.19 wraps inode->i_state in struct inode_state_flags and expects
 * filesystem code to use inode_state_read_once().
 * 6.18 and earlier still exposed a raw bitmask field.
 */
static inline bool smoothfs_compat_inode_is_new(struct inode *inode)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0)
	return inode_state_read_once(inode) & I_NEW;
#else
	return inode->i_state & I_NEW;
#endif
}

#endif /* _SMOOTHFS_COMPAT_H */
