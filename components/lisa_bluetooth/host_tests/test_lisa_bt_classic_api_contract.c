#include "lisa_bt_classic_api.h"

typedef uint8_t (*avrcp_volume_set_fn_t)(uint8_t conidx, uint8_t volume);

static avrcp_volume_set_fn_t s_volume_set = lisa_bt_avrcp_volume_set;

int lisa_bt_classic_api_contract_test(void)
{
    return s_volume_set != 0 ? 0 : 1;
}
