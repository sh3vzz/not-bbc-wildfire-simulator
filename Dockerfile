FROM gcc:13-bookworm

WORKDIR /app
COPY NotBBC_Engine.cpp httplib.h ./
COPY notbbc_frontend ./notbbc_frontend

RUN g++ -O3 -std=c++17 NotBBC_Engine.cpp -lpthread -o not-bbc-engine

EXPOSE 8080
CMD ["./not-bbc-engine"]