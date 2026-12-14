CXX      = g++
CXXFLAGS = -std=c++17 -pthread -Iinclude

all: load_balancer client_verifier

load_balancer: load_balancer.cpp
	$(CXX) $(CXXFLAGS) load_balancer.cpp -o load_balancer

client_verifier: client_verifier.cpp
	$(CXX) $(CXXFLAGS) client_verifier.cpp -o client_verifier

clean:
	rm -f load_balancer client_verifier
