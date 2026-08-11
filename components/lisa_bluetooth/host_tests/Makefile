CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror

TARGETS := test_lisa_bt_classic_api_contract.o test_avrcp_volume_sync_policy

.PHONY: all test clean

all: $(TARGETS)

test_lisa_bt_classic_api_contract.o: test_lisa_bt_classic_api_contract.c
	$(CC) $(CFLAGS) -Ifakes -I.. -c $< -o $@

test_avrcp_volume_sync_policy: test_avrcp_volume_sync_policy.c ../avrcp_volume_sync_policy.c
	$(CC) $(CFLAGS) -I.. $^ -o $@

test: $(TARGETS)
	./test_avrcp_volume_sync_policy

clean:
	$(RM) $(TARGETS)
