#pragma once

#include <stdint.h>

#ifndef SLOT_SIZE
#define SLOT_SIZE 1048576
#endif

#define PORT 8081

// response from the server
struct block_msg
{
    // a unique id each block has.
    int block_id;
    unsigned char data[SLOT_SIZE];
};