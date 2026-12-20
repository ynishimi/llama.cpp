#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>

#include "block.h"

int main(int argc, char const *argv[])
{
    int server_fd, new_socket;
    struct sockaddr_in address;
    int opt = 1;
    socklen_t addrlen = sizeof(address);

    const char *path = argc > 1 ? argv[1] : "test.dat";
    int file_fd = open(path, O_RDONLY);
    if (file_fd < 0)
    {
        perror("open");
        exit(EXIT_FAILURE);
    }

    // Creating socket file descriptor
    if ((server_fd = socket(AF_INET, SOCK_STREAM, 0)) < 0)
    {
        perror("socket failed");
        exit(EXIT_FAILURE);
    }

    // Forcefully attaching socket to the port 8080
    if (setsockopt(server_fd, SOL_SOCKET,
                   SO_REUSEADDR, &opt,
                   sizeof(opt)))
    {
        perror("setsockopt");
        exit(EXIT_FAILURE);
    }
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = INADDR_ANY;
    address.sin_port = htons(PORT);

    // Forcefully attaching socket to the port 8080
    if (bind(server_fd, (struct sockaddr *)&address,
             sizeof(address)) < 0)
    {
        perror("bind failed");
        exit(EXIT_FAILURE);
    }
    if (listen(server_fd, 3) < 0)
    {
        perror("listen");
        exit(EXIT_FAILURE);
    }
    if ((new_socket = accept(server_fd, (struct sockaddr *)&address,
                             &addrlen)) < 0)
    {
        perror("accept");
        exit(EXIT_FAILURE);
    }

    // get requests
    int block_id;
    while (read(new_socket, &block_id, sizeof(block_id)) > 0)
    {
        struct block_msg msg;
        msg.block_id = block_id;
        pread(file_fd, msg.data, SLOT_SIZE, (off_t)block_id * SLOT_SIZE);
        send(new_socket, &msg, sizeof(msg), 0);
        printf("sent block %d\n", block_id);
    }

    // closing the connected socket
    close(new_socket);

    // closing the listening socket
    close(server_fd);
    close(file_fd);
    return 0;
}