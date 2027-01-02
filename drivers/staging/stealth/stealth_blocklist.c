// SPDX-License-Identifier: GPL-2.0-only
/*
 * A large list of blocked names, such as a list of advertising hosts.
 *
 * The rules of the user stay in their own table. This one is built at once and
 * never changed afterwards, a new list replaces it as a whole. That allows a
 * compact layout and a lookup that does not depend on the size of the list.
 *
 * One entry per line, the first character tells the kind:
 *	|name	blocks the name and everything below it
 *	=name	blocks only the name
 *	.name	blocks only what is below the name
 *	@name	lets the name and everything below it through
 *	~name	lets only the name through
 * The line "commit" puts the list in place. Without it nothing changes, so a
 * writer that dies halfway leaves the old list alone.
 */
#include "stealth_net.h"
#include <linux/log2.h>
#include <linux/mm.h>
#include <linux/rcupdate.h>

#define BLOCKLIST_MAX_ENTRIES 1000000
#define BLOCKLIST_MAX_TEXT (32U << 20)
#define BLOCKLIST_FIRST_TEXT (64U << 10)

struct blocklist {
	char *text;		/* entries with their kind, each ends with NUL */
	u32 *slots;		/* offset in text + 1, 0 is a free slot */
	u32 mask;
	u32 entries;
	u32 allowed;
	u32 bytes;
};

struct blocklist_writer {
	struct mutex lock;	/* serializes writes to one open file */
	char *text;
	u32 used, size;
	u32 entries, skipped;
	char line[MAX_DOMAIN_WIRE_LEN + 2];
	u32 line_len;
	bool invalid_line;
};

static struct blocklist __rcu *blocklist;
static DEFINE_MUTEX(blocklist_lock);
static atomic64_t blocklist_hits = ATOMIC64_INIT(0);
static u32 blocklist_skipped;
static struct proc_dir_entry *proc_blocklist_entry;

static void blocklist_free(struct blocklist *list)
{
	if (!list)
		return;
	kvfree(list->slots);
	kvfree(list->text);
	kfree(list);
}

/* Returns the slot of the entry, or the free slot where it belongs. */
static u32 *blocklist_slot(const struct blocklist *list, const char *key)
{
	u32 i = jhash(key, strlen(key), 0) & list->mask;

	while (list->slots[i] && strcmp(list->text + list->slots[i] - 1, key))
		i = (i + 1) & list->mask;
	return &list->slots[i];
}

/* The byte in front of @name takes the kind, the caller has to own it. */
static bool blocklist_has(const struct blocklist *list, char kind, char *name)
{
	char saved = name[-1];
	bool found;

	name[-1] = kind;
	found = *blocklist_slot(list, name - 1) != 0;
	name[-1] = saved;
	return found;
}

static bool blocklist_covers(const struct blocklist *list, char kind, char *name)
{
	while (name) {
		if (blocklist_has(list, kind, name))
			return true;
		name = strchr(name, '.');
		if (name)
			name++;
	}
	return false;
}

static bool blocklist_allows(const struct blocklist *list, char *name)
{
	return list->allowed && (blocklist_has(list, '~', name) ||
				 blocklist_covers(list, '@', name));
}

/* @domain has to be normalized already. */
bool blocklist_refuses(const char *domain)
{
	char buf[MAX_DOMAIN_WIRE_LEN + 2];
	const struct blocklist *list;
	bool refused = false;
	char *parent;

	if (!rcu_access_pointer(blocklist))
		return false;
	buf[0] = '\0';
	strscpy(buf + 1, domain, sizeof(buf) - 1);
	parent = strchr(buf + 1, '.');

	rcu_read_lock();
	list = rcu_dereference(blocklist);
	if (list)
		refused = (blocklist_has(list, '=', buf + 1) ||
			   blocklist_covers(list, '|', buf + 1) ||
			   (parent && blocklist_covers(list, '.', parent + 1))) &&
			  !blocklist_allows(list, buf + 1);
	rcu_read_unlock();
	if (refused)
		atomic64_inc(&blocklist_hits);
	return refused;
}

static int blocklist_commit(struct blocklist_writer *w)
{
	struct blocklist *list = NULL, *old;
	u32 pos, size;

	if (w->entries) {
		list = kzalloc(sizeof(*list), GFP_KERNEL);
		if (!list)
			return -ENOMEM;
		size = roundup_pow_of_two(w->entries * 2);
		list->slots = kvcalloc(size, sizeof(*list->slots), GFP_KERNEL);
		if (!list->slots) {
			kfree(list);
			return -ENOMEM;
		}
		list->mask = size - 1;
		/* The buffer grew in big steps, keep only what is in use. */
		list->text = kvmalloc(w->used, GFP_KERNEL);
		if (list->text) {
			memcpy(list->text, w->text, w->used);
			kvfree(w->text);
			list->bytes = w->used;
		} else {
			list->text = w->text;
			list->bytes = w->size;
		}
		w->text = NULL;
		for (pos = 0; pos < w->used; pos += strlen(list->text + pos) + 1) {
			u32 *slot = blocklist_slot(list, list->text + pos);

			if (!*slot) {
				*slot = pos + 1;
				list->entries++;
				list->allowed += list->text[pos] == '@' ||
						 list->text[pos] == '~';
			}
			cond_resched();
		}
		list->bytes += size * sizeof(*list->slots);
	} else {
		kvfree(w->text);
	}
	w->text = NULL;
	w->used = 0;
	w->size = 0;
	w->entries = 0;

	mutex_lock(&blocklist_lock);
	old = rcu_dereference_protected(blocklist,
					lockdep_is_held(&blocklist_lock));
	rcu_assign_pointer(blocklist, list);
	blocklist_skipped = w->skipped;
	atomic64_set(&blocklist_hits, 0);
	mutex_unlock(&blocklist_lock);
	w->skipped = 0;
	if (old) {
		synchronize_rcu();
		blocklist_free(old);
	}
	return 0;
}

static int blocklist_add(struct blocklist_writer *w, char kind, const char *name)
{
	u32 len = strlen(name) + 2;

	if (w->entries >= BLOCKLIST_MAX_ENTRIES)
		return -ENOSPC;
	if (w->used + len > w->size) {
		u32 size = w->size ? w->size * 2 : BLOCKLIST_FIRST_TEXT;
		char *text;

		if (size > BLOCKLIST_MAX_TEXT)
			return -ENOSPC;
		text = kvmalloc(size, GFP_KERNEL);
		if (!text)
			return -ENOMEM;
		if (w->used)
			memcpy(text, w->text, w->used);
		kvfree(w->text);
		w->text = text;
		w->size = size;
	}
	w->text[w->used] = kind;
	memcpy(w->text + w->used + 1, name, len - 1);
	w->used += len;
	w->entries++;
	return 0;
}

static int blocklist_line(struct blocklist_writer *w)
{
	char name[MAX_DOMAIN_WIRE_LEN + 1];
	char kind = w->line[0];

	if (w->invalid_line) {
		w->skipped++;
		return 0;
	}
	if (w->line_len && w->line[w->line_len - 1] == '\r')
		w->line[--w->line_len] = '\0';
	if (!w->line_len)
		return 0;
	if (!strcmp(w->line, "commit"))
		return blocklist_commit(w);
	/* A single label would refuse a whole top level domain. */
	if (!strchr("|=.@~", kind) || w->line[1] == '*' ||
	    !strchr(w->line + 1, '.') ||
	    normalize_domain(name, sizeof(name), w->line + 1)) {
		w->skipped++;
		return 0;
	}
	return blocklist_add(w, kind, name);
}

static ssize_t blocklist_write(struct file *file, const char __user *buf,
			       size_t count, loff_t *pos)
{
	struct blocklist_writer *w = file->private_data;
	char chunk[256];
	size_t done = 0, len, i;
	int ret = 0;

	if (!stealth_admin_capable())
		return -EPERM;
	if (!w)
		return -EBADF;
	if (mutex_lock_interruptible(&w->lock))
		return -ERESTARTSYS;
	while (done < count && !ret) {
		len = min(count - done, sizeof(chunk));
		if (copy_from_user(chunk, buf + done, len)) {
			ret = -EFAULT;
			break;
		}
		for (i = 0; i < len && !ret; i++) {
			if (chunk[i] == '\n') {
				w->line[w->line_len] = '\0';
				ret = blocklist_line(w);
				w->line_len = 0;
				w->invalid_line = false;
			} else if (!chunk[i] || w->line_len == sizeof(w->line) - 1) {
				w->invalid_line = true;
			} else {
				w->line[w->line_len++] = chunk[i];
			}
		}
		done += len;
		if (fatal_signal_pending(current))
			ret = -EINTR;
		cond_resched();
	}
	mutex_unlock(&w->lock);
	return ret ? ret : count;
}

static ssize_t blocklist_read(struct file *file, char __user *buf, size_t count,
			      loff_t *pos)
{
	u32 entries = 0, allowed = 0, bytes = 0, skipped;
	const struct blocklist *list;
	char text[192];
	int len;

	mutex_lock(&blocklist_lock);
	list = rcu_dereference_protected(blocklist,
					 lockdep_is_held(&blocklist_lock));
	if (list) {
		entries = list->entries;
		allowed = list->allowed;
		bytes = list->bytes;
	}
	skipped = blocklist_skipped;
	mutex_unlock(&blocklist_lock);
	len = scnprintf(text, sizeof(text),
			"entries: %u\nallowed: %u\nskipped: %u\nbytes: %u\nhits: %lld\nlimit: %u\n",
			entries, allowed, skipped, bytes,
			(long long)atomic64_read(&blocklist_hits),
			BLOCKLIST_MAX_ENTRIES);
	return simple_read_from_buffer(buf, count, pos, text, len);
}

static int blocklist_open(struct inode *inode, struct file *file)
{
	struct blocklist_writer *w;

	if (!stealth_admin_capable())
		return -EPERM;
	if (!(file->f_mode & FMODE_WRITE))
		return 0;
	w = kzalloc(sizeof(*w), GFP_KERNEL);
	if (!w)
		return -ENOMEM;
	mutex_init(&w->lock);
	file->private_data = w;
	return 0;
}

static int blocklist_release(struct inode *inode, struct file *file)
{
	struct blocklist_writer *w = file->private_data;

	if (w) {
		kvfree(w->text);
		kfree(w);
	}
	return 0;
}

static const struct proc_ops blocklist_ops = {
	.proc_open    = blocklist_open,
	.proc_read    = blocklist_read,
	.proc_write   = blocklist_write,
	.proc_lseek   = default_llseek,
	.proc_release = blocklist_release,
};

int stealth_blocklist_init(void)
{
	proc_blocklist_entry = proc_create(PROC_BLOCKLIST_FILENAME, 0600, NULL,
					   &blocklist_ops);
	return proc_blocklist_entry ? 0 : -ENOMEM;
}

void stealth_blocklist_cleanup(void)
{
	struct blocklist *old;

	if (proc_blocklist_entry)
		proc_remove(proc_blocklist_entry);
	proc_blocklist_entry = NULL;
	mutex_lock(&blocklist_lock);
	old = rcu_dereference_protected(blocklist,
					lockdep_is_held(&blocklist_lock));
	RCU_INIT_POINTER(blocklist, NULL);
	mutex_unlock(&blocklist_lock);
	synchronize_rcu();
	blocklist_free(old);
}
