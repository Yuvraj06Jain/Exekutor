CC      = cc
CFLAGS  = -Wall -Wextra -g -pthread -Isrc
LDFLAGS = -pthread

BUILD = build

# .c files
COMMON_SRC = $(wildcard src/common/*.c)
SCHED_SRC  = $(wildcard src/scheduler/*.c)
WORKER_SRC = $(wildcard src/worker/*.c)
CLIENT_SRC = $(wildcard src/client/*.c)

# Header files
HEADERS = $(wildcard src/*/*.h)


COMMON_OBJ = $(patsubst src/%.c,$(BUILD)/%.o,$(COMMON_SRC))
SCHED_OBJ  = $(patsubst src/%.c,$(BUILD)/%.o,$(SCHED_SRC))
WORKER_OBJ = $(patsubst src/%.c,$(BUILD)/%.o,$(WORKER_SRC))
CLIENT_OBJ = $(patsubst src/%.c,$(BUILD)/%.o,$(CLIENT_SRC))

all: scheduler worker client


scheduler: $(SCHED_OBJ) $(COMMON_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

worker: $(WORKER_OBJ) $(COMMON_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

client: $(CLIENT_OBJ) $(COMMON_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)


$(BUILD)/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD) scheduler worker client

.PHONY: all clean