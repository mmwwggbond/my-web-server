CXX = g++
CXXFLAGS = -std=c++14 -O2 -Wall -g -lpthread
LDFLAGS = -lmysqlclient

TARGET = server
OBJS = main.o http_conn.o threadpool.o sql_connection_pool.o lst_timer.o log.o

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $(TARGET) $(OBJS) $(LDFLAGS)

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)
