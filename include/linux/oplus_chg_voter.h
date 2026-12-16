/* SPDX-License-Identifier: GPL-2.0 */

/*
 * Copyright (c) 2016-2019 The Linux Foundation. All rights reserved.
 */

#ifndef __OPLUS_CHG_VOTER_H
#define __OPLUS_CHG_VOTER_H

#include <linux/mutex.h>

struct oplus_chg_votable;

enum oplus_chg_votable_type {
	OPLUS_CHG_VOTE_MIN,
	OPLUS_CHG_VOTE_MAX,
	OPLUS_CHG_VOTE_SET_ANY,
	OPLUS_CHG_NUM_VOTABLE_TYPES,
};

bool oplus_chg_is_client_vote_enabled(struct oplus_chg_votable *votable, const char *client_str);
bool oplus_chg_is_client_vote_enabled_locked(struct oplus_chg_votable *votable,
							const char *client_str);
bool oplus_chg_is_override_vote_enabled(struct oplus_chg_votable *votable);
bool oplus_chg_is_override_vote_enabled_locked(struct oplus_chg_votable *votable);
int oplus_chg_get_client_vote(struct oplus_chg_votable *votable, const char *client_str);
int oplus_chg_get_client_vote_locked(struct oplus_chg_votable *votable, const char *client_str);
int oplus_chg_get_effective_result(struct oplus_chg_votable *votable);
int oplus_chg_get_effective_result_locked(struct oplus_chg_votable *votable);
const char *oplus_chg_get_effective_client(struct oplus_chg_votable *votable);
const char *oplus_chg_get_effective_client_locked(struct oplus_chg_votable *votable);
int oplus_chg_vote(struct oplus_chg_votable *votable, const char *client_str, bool state, int val, bool step);
int oplus_chg_vote_override(struct oplus_chg_votable *votable, const char *override_client,
		  bool state, int val, bool step);
int oplus_chg_rerun_election(struct oplus_chg_votable *votable, bool step);
struct oplus_chg_votable *oplus_chg_find_votable(const char *name);
struct oplus_chg_votable *oplus_chg_create_votable(const char *name,
				int votable_type,
				int (*callback)(struct oplus_chg_votable *votable,
						void *data,
						int effective_result,
						const char *effective_client,
						bool step),
				void *data);
void oplus_chg_destroy_votable(struct oplus_chg_votable *votable);
void oplus_chg_lock_votable(struct oplus_chg_votable *votable);
void oplus_chg_unlock_votable(struct oplus_chg_votable *votable);

#endif /* __OPLUS_CHG_VOTER_H */
