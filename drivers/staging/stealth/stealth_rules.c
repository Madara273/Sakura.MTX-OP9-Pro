// SPDX-License-Identifier: GPL-2.0-only
#include "stealth_net.h"

DEFINE_HASHTABLE(dns_rules_hash, HASH_BITS_EXP);
DEFINE_SPINLOCK(rules_lock);
static atomic_t audit_all = ATOMIC_INIT(0);
/* How many apps have all their domains refused. */
static atomic_t refused_apps = ATOMIC_INIT(0);

void rules_table_init(void)
{
	hash_init(dns_rules_hash);
}

static inline u32 calc_rule_hash(const char *domain, uid_t uid)
{
	u32 hash = jhash(domain, strlen(domain), 0);
	return jhash_1word(uid, hash);
}

static inline char normalize_char(unsigned char c)
{
	if (c >= 'A' && c <= 'Z') return c + ('a' - 'A');
	if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') return c;
	return 0;
}

int normalize_domain(char *dst, size_t dst_size, const char *src)
{
	const char *p = src, *label_start;
	size_t out_pos = 0, label_len, i;
	char norm_c;

	if (!src || !dst || dst_size == 0)
		return -EINVAL;
	if (src[0] == '*' && src[1] == '\0') {
		if (dst_size < 2)
		return -EINVAL;
		dst[0] = '*'; dst[1] = '\0';
		return 0;
	}
	if (src[0] == '*' && src[1] == '.') {
		if (dst_size < 3)
		return -EINVAL;
		dst[0] = '*'; dst[1] = '.';
		out_pos = 2; p = src + 2;
	}
	if (*p == '\0' || *p == '.')
		return -EINVAL;
	while (*p) {
		label_start = p; label_len = 0;
		while (*p && *p != '.') { label_len++; p++; }
		if (label_len == 0 || label_len > MAX_LABEL_LEN)
			return -EINVAL;
		if (label_start[0] == '-' || label_start[label_len - 1] == '-')
			return -EINVAL;
		if (out_pos + label_len + (*p == '.' ? 1 : 0) >= dst_size)
			return -EINVAL;
		for (i = 0; i < label_len; i++) {
			norm_c = normalize_char((unsigned char)label_start[i]);
			if (!norm_c)
			return -EINVAL;
			dst[out_pos++] = norm_c;
		}
		if (*p == '.') {
			if (*(p + 1) == '\0' || *(p + 1) == '.')
			return -EINVAL;
			dst[out_pos++] = '.'; p++;
		}
	}
	dst[out_pos] = '\0';
	return 0;
}

const char *action_to_str(enum rule_action act)
{
	switch (act) {
	case ACTION_DROP:  return "DROP";
	case ACTION_BLOCK: return "BLOCK";
	case ACTION_SPOOF: return "SPOOF";
	default:           return "AUDIT";
	}
}

static struct dns_rule_node *find_rule_locked(const char *name, uid_t uid)
{
	struct dns_rule_node *entry;

	hash_for_each_possible(dns_rules_hash, entry, hnode,
			       calc_rule_hash(name, uid)) {
		if (entry->target_uid == uid && !strcmp(entry->domain, name))
			return entry;
	}
	return NULL;
}

/*
 * The exact name first, then the wildcards from the longest to the shortest.
 * The byte in front of each dot becomes the star of the wildcard for a moment.
 */
static struct dns_rule_node *find_named_rule_locked(char *domain, uid_t uid)
{
	struct dns_rule_node *found = find_rule_locked(domain, uid);
	char *dot, saved;

	for (dot = strchr(domain, '.'); dot && !found; dot = strchr(dot + 1, '.')) {
		saved = dot[-1];
		dot[-1] = '*';
		found = find_rule_locked(dot - 1, uid);
		dot[-1] = saved;
	}
	return found;
}

/*
 * The rules of the app win over the rules for all apps. A rule that only records
 * every name comes last, it must not switch off any blocking.
 */
static struct dns_rule_node *find_deciding_rule_locked(char *domain, uid_t uid)
{
	struct dns_rule_node *found;

	found = find_named_rule_locked(domain, uid);
	if (!found) {
		found = find_rule_locked("*", uid);
		if (found && found->action == ACTION_AUDIT)
			found = NULL;
	}
	return found;
}

bool lookup_rule(const char *domain, uid_t uid, struct stealth_rule_match *out_match)
{
	char norm_domain[MAX_DOMAIN_WIRE_LEN + 1];
	struct dns_rule_node *found = NULL;

	if (!domain || !out_match)
		return false;
	if (normalize_domain(norm_domain, sizeof(norm_domain), domain) != 0)
		return false;
	memset(out_match, 0, sizeof(*out_match));

	spin_lock_bh(&rules_lock);
	if (uid != 0) found = find_deciding_rule_locked(norm_domain, uid);
	if (!found) found = find_deciding_rule_locked(norm_domain, 0);
	if (!found && blocklist_refuses(norm_domain)) {
		spin_unlock_bh(&rules_lock);
		out_match->action = ACTION_BLOCK;
		return true;
	}
	if (!found && uid != 0) found = find_rule_locked("*", uid);
	if (!found) found = find_rule_locked("*", 0);
	if (!found) {
		spin_unlock_bh(&rules_lock);
		out_match->action = ACTION_AUDIT;
		return atomic_read(&audit_all);
	}
	out_match->action = found->action;
	out_match->ip_version = found->ip_version;
	out_match->spoofed_ip = found->spoofed_ip;
	atomic64_inc(&found->hit_count);
	spin_unlock_bh(&rules_lock);
	return true;
}

static bool rule_refuses_app(const struct dns_rule_node *rule)
{
	return rule->target_uid && !strcmp(rule->domain, "*") &&
	       (rule->action == ACTION_BLOCK || rule->action == ACTION_DROP);
}

static void count_refused_apps_locked(void)
{
	struct dns_rule_node *entry;
	int bkt, count = 0;

	hash_for_each(dns_rules_hash, bkt, entry, hnode)
		count += rule_refuses_app(entry);
	atomic_set(&refused_apps, count);
}

/*
 * An app with every domain refused gets no network at all, not even by bare
 * address. Rules that let single domains through keep it on name checks only.
 */
bool app_is_refused(uid_t uid, enum rule_action *action)
{
	struct dns_rule_node *entry;
	bool refused = false;
	int bkt;

	if (likely(!atomic_read(&refused_apps)) || !uid)
		return false;
	spin_lock_bh(&rules_lock);
	hash_for_each_possible(dns_rules_hash, entry, hnode,
			       calc_rule_hash("*", uid)) {
		if (entry->target_uid != uid || !rule_refuses_app(entry))
			continue;
		*action = entry->action;
		refused = true;
		break;
	}
	if (refused) {
		hash_for_each(dns_rules_hash, bkt, entry, hnode) {
			if (entry->target_uid == uid &&
			    (entry->action == ACTION_AUDIT ||
			     entry->action == ACTION_SPOOF)) {
				refused = false;
				break;
			}
		}
	}
	spin_unlock_bh(&rules_lock);
	return refused;
}

bool audit_all_enabled(void)
{
	return atomic_read(&audit_all) != 0;
}

void audit_all_set(bool enabled)
{
	atomic_set(&audit_all, enabled ? 1 : 0);
}

static void apply_rule_ip(struct dns_rule_node *node, u8 ver, __be32 v4, const struct in6_addr *v6)
{
	size_t ip_sz = sizeof(node->spoofed_ip);
	node->ip_version = ver;
	memset(&node->spoofed_ip, 0, ip_sz);
	if (ver == 4) node->spoofed_ip.v4 = v4;
	else if (ver == 6 && v6) node->spoofed_ip.v6 = *v6;
}

int rule_add_or_update(uid_t uid, enum rule_action act, const char *domain,
		       u8 ip_ver, __be32 v4_ip, const struct in6_addr *v6_ip)
{
	char norm_domain[MAX_DOMAIN_WIRE_LEN + 1];
	size_t norm_domain_sz = sizeof(norm_domain);
	struct dns_rule_node *entry, *existing;
	size_t entry_sz = sizeof(*entry);
	u32 hash;

	if (normalize_domain(norm_domain, norm_domain_sz, domain) != 0)
		return -EINVAL;
	entry = kzalloc(entry_sz, GFP_KERNEL);
	if (!entry)
		return -ENOMEM;
	hash = calc_rule_hash(norm_domain, uid);
	spin_lock_bh(&rules_lock);
	hash_for_each_possible(dns_rules_hash, existing, hnode, hash) {
		if (existing->target_uid != uid || strcmp(existing->domain, norm_domain) != 0)
		continue;
		existing->action = act;
		apply_rule_ip(existing, ip_ver, v4_ip, v6_ip);
		count_refused_apps_locked();
		spin_unlock_bh(&rules_lock);
		kfree(entry);
		return 0;
	}
	strscpy(entry->domain, norm_domain, sizeof(entry->domain));
	entry->target_uid = uid;
	entry->action = act;
	apply_rule_ip(entry, ip_ver, v4_ip, v6_ip);
	atomic64_set(&entry->hit_count, 0);
	hash_add(dns_rules_hash, &entry->hnode, hash);
	count_refused_apps_locked();
	spin_unlock_bh(&rules_lock);
	return 0;
}

void rule_delete(uid_t uid, const char *domain)
{
	char norm_domain[MAX_DOMAIN_WIRE_LEN + 1];
	size_t norm_domain_sz = sizeof(norm_domain);
	struct dns_rule_node *entry;
	struct hlist_node *tmp;
	u32 hash;

	if (normalize_domain(norm_domain, norm_domain_sz, domain) != 0)
		return;
	hash = calc_rule_hash(norm_domain, uid);
	spin_lock_bh(&rules_lock);
	hash_for_each_possible_safe(dns_rules_hash, entry, tmp, hnode, hash) {
		if (entry->target_uid == uid && strcmp(entry->domain, norm_domain) == 0) {
			hash_del(&entry->hnode);
			kfree(entry);
			count_refused_apps_locked();
			break;
		}
	}
	spin_unlock_bh(&rules_lock);
}

void rules_flush(void)
{
	struct dns_rule_node *entry;
	struct hlist_node *tmp;
	int bkt;

	spin_lock_bh(&rules_lock);
	hash_for_each_safe(dns_rules_hash, bkt, tmp, entry, hnode) {
		hash_del(&entry->hnode);
		kfree(entry);
	}
	atomic_set(&refused_apps, 0);
	spin_unlock_bh(&rules_lock);
	audit_all_set(false);
}

void rules_table_cleanup(void)
{
	rules_flush();
}
