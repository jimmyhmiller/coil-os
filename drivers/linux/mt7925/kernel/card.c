// SPDX-License-Identifier: GPL-2.0-only
/* Settings that are specific to the MT7925 driver. */
#include "mt7925/mt7925.h"
#include "card.h"

/*
 * Coil OS polls the card's interrupt status, which needs the card awake, so turn
 * off the driver's idle sleep. Not through mt7925_set_runtime_pm(): that also tells
 * mac80211 to expect every beacon, but the driver still has the card filter them
 * after each association, and mac80211 would report a loss every second.
 */
void card_stay_awake(struct wiphy *wiphy)
{
	struct ieee80211_hw *hw = wiphy_to_ieee80211_hw(wiphy);
	struct mt792x_dev *dev = mt792x_hw_dev(hw);

	mutex_lock(&dev->mt76.mutex);
	dev->pm.enable = false;
	mt76_connac_pm_wake(&dev->mphy, &dev->pm);
	dev->pm.enable_user = false;
	mutex_unlock(&dev->mt76.mutex);
}
