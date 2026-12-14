#pragma once

#include <stdint.h>

#ifndef SLOT_SIZE
#define SLOT_SIZE 8
#endif

// response from the server
struct block_msg
{
    // a unique id each block has.
    int block_id;
    unsigned char data[SLOT_SIZE];
};