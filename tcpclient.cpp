#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <errno.h>
#include <fcntl.h>

#define PACKET_MAX_SIZE 65536
#define MAX_RETRIES 10
#define RETRY_DELAY_MS 100
#define PHONE_NUMBER_LENGTH 12
#define OK_RESPONSE_SIZE 2

typedef struct {
    int socket_fd;
    int port;
    struct sockaddr_in addr;
} client_t;

void create_socket(client_t* client) {
    client->socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (client->socket_fd < 0) {
        perror("Socket creation failed");
        exit(EXIT_FAILURE);
    }
}

void set_address(client_t* client, const char* address) {
    char address_copy[256];
    strncpy(address_copy, address, sizeof(address_copy) - 1);
    address_copy[sizeof(address_copy) - 1] = '\0';

    char* port_str = strchr(address_copy, ':');
    if (!port_str) {
        fprintf(stderr, "Invalid address format\n");
        exit(EXIT_FAILURE);
    }
    *port_str = '\0';
    port_str++;

    client->port = atoi(port_str);
    if (client->port <= 0 || client->port > 65535) {
        fprintf(stderr, "Invalid port number\n");
        exit(EXIT_FAILURE);
    }

    memset(&client->addr, 0, sizeof(client->addr));
    client->addr.sin_family = AF_INET;
    client->addr.sin_port = htons(client->port);

    if (inet_pton(AF_INET, address_copy, &client->addr.sin_addr) <= 0) {
        perror("Invalid address/Address not supported");
        exit(EXIT_FAILURE);
    }
}

void connect_to_server(client_t* client) {
    int retries = 0;
    while (retries < MAX_RETRIES) {
        if (connect(client->socket_fd, (struct sockaddr*)&client->addr, sizeof(client->addr)) == 0) {
            return;
        }
        usleep(RETRY_DELAY_MS * 1000);
        retries++;
    }
    perror("Connection failed after retries");
    close(client->socket_fd);
    exit(EXIT_FAILURE);
}

void send_data(client_t* client, const void* data, size_t data_len) {
    ssize_t sent = 0;
    while (sent < (ssize_t)data_len) {
        ssize_t res = send(client->socket_fd, (const char*)data + sent, data_len - sent, 0);
        if (res < 0) {
            perror("send failed");
            close(client->socket_fd);
            exit(EXIT_FAILURE);
        }
        sent += res;
    }
}

int wait_for_ok(client_t* client) {
    char ok_buf[OK_RESPONSE_SIZE];
    ssize_t received = 0;

    while (received < OK_RESPONSE_SIZE) {
        ssize_t res = recv(client->socket_fd, ok_buf + received, OK_RESPONSE_SIZE - received, 0);
        if (res <= 0) {
            perror("recv failed");
            return 0;
        }
        received += res;
    }

    if (ok_buf[0] != 'o' || ok_buf[1] != 'k') {
        fprintf(stderr, "Invalid confirmation received\n");
        return 0;
    }
    return 1;
}

int main(int argc, char* argv[]) {
    if (argc != 3) {
        fprintf(stderr, "Usage: %s [address:port] [filename]\n", argv[0]);
        exit(EXIT_FAILURE);
    }

    const char* address = argv[1];
    const char* filename = argv[2];

    client_t client;
    create_socket(&client);
    set_address(&client, address);
    connect_to_server(&client);

    // Send 'put' command
    const char put_cmd[] = { 'p', 'u', 't' };
    send_data(&client, put_cmd, sizeof(put_cmd));

    FILE* messages_file = fopen(filename, "r");
    if (!messages_file) {
        perror("Failed to open file");
        close(client.socket_fd);
        exit(EXIT_FAILURE);
    }

    uint32_t message_n = 0;
    char line[PACKET_MAX_SIZE];
    int message_count = 0;

    while (fgets(line, sizeof(line), messages_file)) {
        // Remove newline if present
        line[strcspn(line, "\n")] = '\0';

        int dd, mm, yyyy;
        int16_t AA;
        char phone[PHONE_NUMBER_LENGTH + 1];
        char message[PACKET_MAX_SIZE];

        // Parse line
        if (sscanf(line, "%d.%d.%d %hd %12s %[^\n]", &dd, &mm, &yyyy, &AA, phone, message) != 6) {
            fprintf(stderr, "Invalid line format: %s\n", line);
            continue;
        }

        // Check phone number format
        if (strlen(phone) != PHONE_NUMBER_LENGTH || phone[0] != '+' || phone[1] != '7') {
            fprintf(stderr, "Invalid phone number format: %s\n", phone);
            continue;
        }

        // Prepare packet
        uint8_t packet[PACKET_MAX_SIZE];
        size_t packet_size = 0;

        // Message number (4 bytes)
        uint32_t message_n_network = htonl(message_n);
        memcpy(packet + packet_size, &message_n_network, sizeof(uint32_t));
        packet_size += sizeof(uint32_t);

        // Day (1 byte)
        packet[packet_size++] = (uint8_t)dd;

        // Month (1 byte)
        packet[packet_size++] = (uint8_t)mm;

        // Year (2 bytes)
        uint16_t year_network = htons((uint16_t)yyyy);
        memcpy(packet + packet_size, &year_network, sizeof(uint16_t));
        packet_size += sizeof(uint16_t);

        // AA (2 bytes)
        int16_t AA_network = htons(AA);
        memcpy(packet + packet_size, &AA_network, sizeof(int16_t));
        packet_size += sizeof(int16_t);

        // Phone number (12 bytes)
        memcpy(packet + packet_size, phone, PHONE_NUMBER_LENGTH);
        packet_size += PHONE_NUMBER_LENGTH;

        // Message (N+1 bytes)
        size_t message_len = strlen(message);
        if (packet_size + message_len + 1 > PACKET_MAX_SIZE) {
            fprintf(stderr, "Message too long, skipping: %s\n", message);
            continue;
        }
        memcpy(packet + packet_size, message, message_len);
        packet_size += message_len;
        packet[packet_size++] = '\0'; // Null terminator

        // Send packet
        send_data(&client, packet, packet_size);
        message_n++;
        message_count++;

        // Wait for OK response
        if (!wait_for_ok(&client)) {
            fprintf(stderr, "Failed to receive OK confirmation\n");
            break;
        }

        // Check for stop command
        if (strcmp(message, "stop") == 0) {
            break;
        }
    }

    fclose(messages_file);
    close(client.socket_fd);
    return 0;
}