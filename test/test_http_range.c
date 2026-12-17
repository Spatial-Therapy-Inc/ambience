#include "http_range.h"

#include <assert.h>
#include <stdio.h>

#define FULL "HTTP/1.1 200 OK\r\nContent-Length: 438309\r\n"
#define PART "HTTP/1.1 206 Partial Content\r\ncontent-length: 405541\r\n"
#define RANGE "Content-Range: bytes 32768-438308/438309\r\n"

int main(void) {
    assert(http_body_length(FULL "\r\n", 0, 0) == 438309);
    assert(http_body_length(FULL "\r\n", 0, 438309) == 438309);
    assert(http_body_length(PART RANGE "\r\n", 32768, 438309) == 405541);
    assert(http_body_length(FULL "\r\n", 32768, 438309) < 0);
    assert(http_body_length(FULL "\r\n", 0, 438308) < 0);
    assert(http_body_length(PART RANGE "\r\n", 0, 438309) < 0);
    assert(http_body_length(PART "\r\n", 32768, 438309) < 0);
    assert(http_body_length(PART "Content-Range: bytes 32767-438307/438309\r\n\r\n", 32768, 438309) < 0);
    assert(http_body_length(PART "Content-Range: bytes 32768-438308/438310\r\n\r\n", 32768, 438309) < 0);
    assert(http_body_length(PART RANGE "\r\n", 438309, 438309) < 0);
    assert(http_body_length(FULL "Transfer-Encoding: chunked\r\n\r\n", 0, 0) < 0);
    assert(http_body_length("HTTP/1.1 200 OK\r\nContent-Length: 8x\r\n\r\n", 0, 8) < 0);
    puts("PASS full and resumed downloads, rejected wrong ranges and lengths");
}
