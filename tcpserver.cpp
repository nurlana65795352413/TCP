#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#endif

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>

#define DATA_BUFFER_SIZE 350000
#define MAX_CLIENTS 128
#define MAX_PENDING_CONNS 128

typedef struct {
    SOCKET socket_fd;
    char data_buf[DATA_BUFFER_SIZE];
    int data_size;
    struct sockaddr_in client_addr;
    int header_processed;
} ClientConnection;

void DisconnectClient(ClientConnection** conn_list, int* conn_count, int idx) {
    ClientConnection* client = conn_list[idx];
    if (client) {
        closesocket(client->socket_fd);
        free(client);
    }
    for (int i = idx; i < (*conn_count) - 1; i++) {
        conn_list[i] = conn_list[i + 1];
    }
    (*conn_count)--;
}

void log_message(FILE* log_file, const char* client_addr, uint8_t day, uint8_t month,
    uint16_t year, int16_t AA, const char* phone, const char* msg) {
    fprintf(log_file, "%s %02d.%02d.%04d %hd %s %s\n",
        client_addr, day, month, year, AA, phone, msg);
    fflush(log_file);
}

void send_ok(SOCKET s) {
    char ok[] = { 'o', 'k' };
    send(s, ok, sizeof(ok), 0);
}

ClientConnection* CreateClientConnection(SOCKET client_sock, struct sockaddr_in client_addr) {
    ClientConnection* conn = (ClientConnection*)malloc(sizeof(ClientConnection));
    if (!conn) return NULL;

    u_long mode = 1;
    if (ioctlsocket(client_sock, FIONBIO, &mode) != 0) {
        free(conn);
        return NULL;
    }

    conn->socket_fd = client_sock;
    conn->data_size = 0;
    conn->client_addr = client_addr;
    conn->header_processed = 0;

    return conn;
}

int ProcessMessage(ClientConnection* client, FILE* log_file) {
    uint8_t* msg_ptr = (uint8_t*)(client->data_buf);
    uint32_t serial_num = ntohl(*(uint32_t*)(msg_ptr));
    uint8_t msg_day = msg_ptr[4];
    uint8_t msg_month = msg_ptr[5];
    uint16_t msg_year = ntohs(*(uint16_t*)(msg_ptr + 6));
    int16_t msg_AA = ntohs(*(int16_t*)(msg_ptr + 8));

    char phone_num[13];
    memcpy(phone_num, msg_ptr + 10, 12);
    phone_num[12] = '\0';

    char* msg_text = (char*)(msg_ptr + 22);

    char client_ident[INET_ADDRSTRLEN + 6];
    inet_ntop(AF_INET, &client->client_addr.sin_addr, client_ident, INET_ADDRSTRLEN);
    sprintf(client_ident + strlen(client_ident), ":%d", ntohs(client->client_addr.sin_port));

    if (strcmp(msg_text, "stop") == 0) {
        log_message(log_file, client_ident, msg_day, msg_month, msg_year, msg_AA, phone_num, msg_text);
        send_ok(client->socket_fd);
        return 1; // Signal to stop server
    }

    log_message(log_file, client_ident, msg_day, msg_month, msg_year, msg_AA, phone_num, msg_text);
    send_ok(client->socket_fd);
    return 0;
}

int main(int argc, char* argv[]) {
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <port>\n", argv[0]);
        return 1;
    }

    int port_num = atoi(argv[1]);
    if (port_num <= 0 || port_num > 65535) {
        fprintf(stderr, "Invalid port number\n");
        return 1;
    }

    WSADATA ws_info;
    if (WSAStartup(MAKEWORD(2, 2), &ws_info) != 0) {
        fprintf(stderr, "WSA initialization failed\n");
        return 1;
    }

    SOCKET main_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (main_socket == INVALID_SOCKET) {
        fprintf(stderr, "Socket creation failed\n");
        WSACleanup();
        return 1;
    }

    int sock_opt = 1;
    setsockopt(main_socket, SOL_SOCKET, SO_REUSEADDR, (const char*)&sock_opt, sizeof(sock_opt));

    struct sockaddr_in server_info;
    memset(&server_info, 0, sizeof(server_info));
    server_info.sin_family = AF_INET;
    server_info.sin_addr.s_addr = htonl(INADDR_ANY);
    server_info.sin_port = htons(port_num);

    if (bind(main_socket, (struct sockaddr*)&server_info, sizeof(server_info)) == SOCKET_ERROR) {
        fprintf(stderr, "Binding failed\n");
        closesocket(main_socket);
        WSACleanup();
        return 1;
    }

    if (listen(main_socket, MAX_PENDING_CONNS) == SOCKET_ERROR) {
        fprintf(stderr, "Listen failed\n");
        closesocket(main_socket);
        WSACleanup();
        return 1;
    }

    u_long nonblock = 1;
    if (ioctlsocket(main_socket, FIONBIO, &nonblock) != 0) {
        fprintf(stderr, "Non-blocking mode failed\n");
        closesocket(main_socket);
        WSACleanup();
        return 1;
    }

    FILE* message_log = fopen("msg.txt", "w");
    if (!message_log) {
        fprintf(stderr, "Log file creation failed\n");
        closesocket(main_socket);
        WSACleanup();
        return 1;
    }

    ClientConnection* client_list[MAX_CLIENTS] = { NULL };
    int active_connections = 0;

    int server_running = 1;
    printf("Server started on port %d\n", port_num);

    while (server_running) {
        fd_set read_fds;
        fd_set except_fds;
        FD_ZERO(&read_fds);
        FD_ZERO(&except_fds);

        // Добавляем основной сокет в набор
        FD_SET(main_socket, &read_fds);
        FD_SET(main_socket, &except_fds);

        SOCKET max_fd = main_socket;

        // Добавляем клиентские сокеты в набор
        for (int i = 0; i < active_connections; i++) {
            SOCKET fd = client_list[i]->socket_fd;
            FD_SET(fd, &read_fds);
            FD_SET(fd, &except_fds);
            if (fd > max_fd) max_fd = fd;
        }

        // Ожидаем активности с таймаутом 1 секунда
        struct timeval timeout;
        timeout.tv_sec = 1;
        timeout.tv_usec = 0;

        int activity = select(max_fd + 1, &read_fds, NULL, &except_fds, &timeout);

        if (activity == SOCKET_ERROR) {
            fprintf(stderr, "Select failed\n");
            break;
        }

        if (activity == 0) {
            // Таймаут, ничего не произошло
            continue;
        }

        // Проверяем исключительные ситуации
        for (int i = 0; i < active_connections; i++) {
            if (FD_ISSET(client_list[i]->socket_fd, &except_fds)) {
                printf("Exception on client socket, disconnecting\n");
                DisconnectClient(client_list, &active_connections, i);
                i--; // Уменьшаем индекс, так как массив сдвинулся
            }
        }

        // Проверяем новое подключение
        if (FD_ISSET(main_socket, &read_fds)) {
            struct sockaddr_in client_info;
            int addr_size = sizeof(client_info);
            SOCKET client_socket = accept(main_socket, (struct sockaddr*)&client_info, &addr_size);

            if (client_socket != INVALID_SOCKET) {
                if (active_connections < MAX_CLIENTS) {
                    ClientConnection* new_client = CreateClientConnection(client_socket, client_info);
                    if (new_client) {
                        client_list[active_connections++] = new_client;
                        printf("New connection from %s:%d\n",
                            inet_ntoa(client_info.sin_addr), ntohs(client_info.sin_port));
                    }
                    else {
                        closesocket(client_socket);
                    }
                }
                else {
                    printf("Connection rejected (max clients) %s:%d\n",
                        inet_ntoa(client_info.sin_addr), ntohs(client_info.sin_port));
                    closesocket(client_socket);
                }
            }
        }

        // Проверяем активность клиентов
        for (int i = 0; i < active_connections; i++) {
            if (FD_ISSET(client_list[i]->socket_fd, &read_fds)) {
                char recv_buf[DATA_BUFFER_SIZE];
                int bytes_read = recv(client_list[i]->socket_fd, recv_buf, sizeof(recv_buf), 0);

                if (bytes_read <= 0) {
                    // Соединение закрыто или ошибка
                    printf("Client disconnected: %s:%d\n",
                        inet_ntoa(client_list[i]->client_addr.sin_addr),
                        ntohs(client_list[i]->client_addr.sin_port));
                    DisconnectClient(client_list, &active_connections, i);
                    i--; // Уменьшаем индекс, так как массив сдвинулся
                    continue;
                }

                // Обработка полученных данных
                ClientConnection* client = client_list[i];
                if (client->data_size + bytes_read < DATA_BUFFER_SIZE) {
                    memcpy(client->data_buf + client->data_size, recv_buf, bytes_read);
                    client->data_size += bytes_read;
                }
                else {
                    client->data_size = 0;
                    continue;
                }

                if (!client->header_processed && client->data_size >= 3) {
                    if (strncmp(client->data_buf, "put", 3) == 0) {
                        memmove(client->data_buf, client->data_buf + 3, client->data_size - 3);
                        client->data_size -= 3;
                        client->header_processed = 1;
                        printf("Command prefix skipped %s:%d\n",
                            inet_ntoa(client->client_addr.sin_addr),
                            ntohs(client->client_addr.sin_port));
                    }
                    else {
                        client->header_processed = 1;
                    }
                }

                while (client->header_processed && client->data_size >= 22) {
                    int msg_size = 0;
                    int null_found = 0;

                    for (int j = 22; j < client->data_size; j++) {
                        if (client->data_buf[j] == '\0') {
                            msg_size = j - 22;
                            null_found = 1;
                            break;
                        }
                    }

                    if (!null_found) break;

                    int full_msg_size = 22 + msg_size + 1;

                    if (ProcessMessage(client, message_log)) {
                        server_running = 0;
                        goto cleanup;
                    }

                    memmove(client->data_buf,
                        client->data_buf + full_msg_size,
                        client->data_size - full_msg_size);
                    client->data_size -= full_msg_size;
                }
            }
        }
    }

cleanup:
    for (int i = 0; i < active_connections; i++) {
        if (client_list[i]) {
            closesocket(client_list[i]->socket_fd);
            free(client_list[i]);
        }
    }

    closesocket(main_socket);
    fclose(message_log);
    WSACleanup();
    return 0;
}