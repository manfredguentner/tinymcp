CC      = gcc
CFLAGS  = -std=c99 -D_POSIX_C_SOURCE=200809L -Os -s -Wall -Wextra -pthread
LDFLAGS = -pthread

TARGET  = tinymcp
SRCS    = main.c plugin.c runner.c cJSON.c
OBJS    = $(SRCS:.c=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c common.h cJSON.h
	$(CC) $(CFLAGS) -c $< -o $@

cJSON.o: cJSON.c cJSON.h
	$(CC) $(CFLAGS) -Wno-unused-parameter -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)
