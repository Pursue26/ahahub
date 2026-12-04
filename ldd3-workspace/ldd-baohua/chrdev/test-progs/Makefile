CC = gcc
CFLAGS = -Wall -O2
LDFLAGS = -lm -lpthread

# 测试程序列表
TESTS = globalmem_test \
        globalfifo_poll_test \
        globalfifo_async_test \
        second_timer_test \
		async_signal_demo

# 源文件
COMMON_SRC = common.c
COMMON_OBJ = common.o

all: $(TESTS)

globalmem_test: globalmem_test.o $(COMMON_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

globalfifo_poll_test: globalfifo_poll_test.o $(COMMON_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

globalfifo_async_test: globalfifo_async_test.o $(COMMON_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

second_timer_test: second_timer_test.o $(COMMON_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

async_signal_demo: async_signal_demo.o
	$(CC) -o $@ $^ $(LDFLAGS)

%.o: %.c common.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f *.o $(TESTS)

.PHONY: all clean
