/*
 * SPDX-License-Identifier: MIT
 *
 * Portions of this work reference code distributed under the BSD 3-Clause
 * License. The original license text is provided in THIRD_PARTY_LICENSES.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

// Config
#define NUM_BUS (2)
#define NUM_DEV (0)
#define NUM_FUNC (0)

#define DEFAULT_SPDM_PLATFORM_PORT (2323)

#define SOCKET_SPDM_COMMAND_NORMAL (0x0001)
#define SOCKET_SPDM_COMMAND_OOB_ENCAP_KEY_UPDATE (0x8001)
#define SOCKET_SPDM_COMMAND_CONTINUE (0xFFFD)
#define SOCKET_SPDM_COMMAND_SHUTDOWN (0xFFFE)
#define SOCKET_SPDM_COMMAND_UNKOWN (0xFFFF)
#define SOCKET_SPDM_COMMAND_TEST (0xDEAD)

#define SOCKET_TRANSPORT_TYPE_PCI_DOE (0x02)

uint16_t host_port  = DEFAULT_SPDM_PLATFORM_PORT;

#define BUF_SIZE (4096)

#define PCI_DOE_CTRL   (0x08)
#define PCI_DOE_STATUS (0x0c)
#define PCI_DOE_WRITE  (0x10)
#define PCI_DOE_READ   (0x14)

#define PCI_DOE_CTRL_GO                     (0x80000000u)
#define PCI_DOE_STATUS_BUSY                 (0x00000001u)
#define PCI_DOE_STATUS_ERROR                (0x00000004u)
#define PCI_DOE_STATUS_DATA_OBJECT_READY    (0x80000000u)
#define PCI_DOE_DATA_OBJECT_HEADER_2_LENGTH (0x0003ffffu)

typedef struct {
    int config_fd;
    uint32_t doe_cap_offset;
} doe_device_t;

static void dump_hex16(const uint8_t *buf, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        printf("%02X ", buf[i]);
    }
    printf("\n");
}

bool doe_device_init_from_bdf(doe_device_t *dev)
{
    if (dev == NULL) {
        return false;
    }

    memset(dev, 0, sizeof(*dev));
    dev->config_fd = -1;
    dev->doe_cap_offset = 0;

    char path[128] = {};
    snprintf(path, sizeof(path),
             "/sys/bus/pci/devices/0000:%02X:%01X%01X.0/config",
             NUM_BUS, NUM_DEV, NUM_FUNC);

    printf("DOE: opening config space: %s\n", path);

    int fd = open(path, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "DOE: failed to open config (%d)\n", errno);
        return false;
    }

    dev->config_fd = fd;

    const uint16_t DOE_CAP_ID = 0x2e;
    uint32_t offset = 0x100;

    while (offset != 0) {
        uint32_t header = 0;
        ssize_t n = pread(dev->config_fd, &header, sizeof(header), offset);
        if (n != (ssize_t)sizeof(header)) {
            fprintf(stderr, "DOE: read ECAP header failed at 0x%03X\n", offset);
            close(dev->config_fd);
            dev->config_fd = -1;
            return false;
        }

        uint16_t cap_id = (uint16_t)(header & 0xffffu);
        uint32_t next = (header >> 20) & 0xfffu;

        printf("DOE: ECAP @0x%03X cap_id=0x%04X next=0x%03X\n",
               offset, cap_id, next);

        if (cap_id == DOE_CAP_ID) {
            dev->doe_cap_offset = offset;
            printf("DOE: found DOE capability at offset 0x%03X\n", dev->doe_cap_offset);
            return true;
        }

        if (next == 0 || next < 0x100 || next >= 0x1000) {
            break;
        }

        offset = next;
    }

    fprintf(stderr, "DOE: DOE capability not found\n");
    close(dev->config_fd);
    dev->config_fd = -1;
    dev->doe_cap_offset = 0;

    return false;
}

void doe_device_deinit(doe_device_t *dev)
{
    if (dev == NULL) {
        return;
    }

    if (dev->config_fd >= 0) {
        close(dev->config_fd);
    }

    dev->config_fd = -1;
    dev->doe_cap_offset = 0;
}

static bool doe_wait_idle(doe_device_t *dev)
{
    if (dev == NULL || dev->config_fd < 0) {
        return false;
    }

    uint32_t status = 0;
    const int max_retry = 1000;

    for (int i = 0; i < max_retry; ++i) {
        ssize_t n = pread(dev->config_fd,
                          &status,
                          sizeof(status),
                          dev->doe_cap_offset + PCI_DOE_STATUS);
        if (n != (ssize_t)sizeof(status)) {
            return false;
        }

        if ((status & PCI_DOE_STATUS_BUSY) == 0 &&
            (status & PCI_DOE_STATUS_DATA_OBJECT_READY) == 0) {
            return true;
        }

        usleep(1000);
    }

    fprintf(stderr, "DOE: wait_idle timeout, status=0x%08X\n", status);
    return false;
}

static bool doe_wait_response_ready(doe_device_t *dev)
{
    if (dev == NULL || dev->config_fd < 0) {
        return false;
    }

    uint32_t status = 0;
    const int max_retry = 10000000;

    for (int i = 0; i < max_retry; ++i) {
        ssize_t n = pread(dev->config_fd,
                          &status,
                          sizeof(status),
                          dev->doe_cap_offset + PCI_DOE_STATUS);
        if (n != (ssize_t)sizeof(status)) {
            fprintf(stderr, "DOE: read 0x%08lX bytes \n", n);
            return false;
        }

        if (status & PCI_DOE_STATUS_ERROR) {
            fprintf(stderr, "DOE: status error bit set: 0x%08X\n", status);
            return false;
        }

        if (status & PCI_DOE_STATUS_DATA_OBJECT_READY) {
            return true;
        }

        usleep(1000);
    }

    fprintf(stderr, "DOE: wait_response_ready timeout, status=0x%08X\n", status);
    return false;
}

bool doe_device_transact(doe_device_t  *dev,
                         const uint8_t *req,
                         uint32_t       req_size,
                         uint8_t       *rsp,
                         uint32_t      *rsp_size)
{
    if (dev == NULL || dev->config_fd < 0 ||
        req == NULL || req_size == 0 ||
        rsp == NULL || rsp_size == NULL || *rsp_size == 0) {
        return false;
    }

    printf("DOE: <<< REQ len=%u bytes\n", req_size);
    dump_hex16(req, req_size);

    if (!doe_wait_idle(dev)) {
        return false;
    }

    uint32_t offset = dev->doe_cap_offset;

    uint32_t dwords = (req_size + 3u) / 4u;
    for (uint32_t i = 0; i < dwords; ++i) {
        uint32_t word = 0;
        uint32_t byte_offset = i * 4u;
        uint32_t remaining = 0;

        if (byte_offset < req_size) {
            remaining = req_size - byte_offset;
            if (remaining >= 4u) {
                memcpy(&word, req + byte_offset, 4u);
            } else {
                memcpy(&word, req + byte_offset, remaining);
            }
        }

        ssize_t n = pwrite(dev->config_fd,
                           &word,
                           sizeof(word),
                           offset + PCI_DOE_WRITE);
        if (n != (ssize_t)sizeof(word)) {
            return false;
        }
    }

    uint32_t ctrl = 0;
    ssize_t n_ctrl = pread(dev->config_fd,
                           &ctrl,
                           sizeof(ctrl),
                           offset + PCI_DOE_CTRL);
    if (n_ctrl != (ssize_t)sizeof(ctrl)) {
        return false;
    }

    ctrl |= PCI_DOE_CTRL_GO;

    n_ctrl = pwrite(dev->config_fd,
                    &ctrl,
                    sizeof(ctrl),
                    offset + PCI_DOE_CTRL);
    if (n_ctrl != (ssize_t)sizeof(ctrl)) {
        return false;
    }

    if (!doe_wait_response_ready(dev)) {
        return false;
    }

    uint32_t max_bytes = *rsp_size;
    uint32_t bytes_written = 0;
    uint32_t total_dwords = 0;

    for (uint32_t i = 0;; ++i) {
        uint32_t word = 0;
        ssize_t n = pread(dev->config_fd,
                          &word,
                          sizeof(word),
                          offset + PCI_DOE_READ);
        if (n != (ssize_t)sizeof(word)) {
            return false;
        }
        
        n = pwrite(dev->config_fd,
                    &word,
                    sizeof(word),
                    offset + PCI_DOE_READ);
        if (n != (ssize_t)sizeof(word)) {
            return false;
        }

        if (i == 1) {
            uint32_t length_dw = word & PCI_DOE_DATA_OBJECT_HEADER_2_LENGTH;
            if (length_dw == 0) {
                return false;
            }
            total_dwords = length_dw;
        }

        if (bytes_written + 4u <= max_bytes) {
            memcpy(rsp + bytes_written, &word, 4u);
        } else if (bytes_written < max_bytes) {
            uint32_t remain = max_bytes - bytes_written;
            memcpy(rsp + bytes_written, &word, remain);
        }

        bytes_written += 4u;

        if (total_dwords != 0 && (i + 1u) >= total_dwords) {
            break;
        }
    }

    if (bytes_written > max_bytes) {
        bytes_written = max_bytes;
    }

    *rsp_size = bytes_written;

    printf("DOE: RSP >>> len=%u bytes\n", *rsp_size);
    dump_hex16(rsp, *rsp_size);

    return true;
}

static bool read_bytes(int sock_fd, uint8_t *buffer, size_t number_of_bytes)
{
    ssize_t number_received = 0;

    while ((size_t)number_received < number_of_bytes) {
        ssize_t result = recv(sock_fd,
                              buffer + number_received,
                              number_of_bytes - (size_t)number_received,
                              0);
        if (result <= 0) {
            return false;
        }
        number_received += result;
    }

    return true;
}

static bool read_data32(int sock_fd, uint32_t *data)
{
    if (!read_bytes(sock_fd, (uint8_t *)data, sizeof(uint32_t))) {
        return false;
    }

    *data = ntohl(*data);
    return true;
}

static bool read_multiple_bytes(int sock_fd,
                                uint8_t *buffer,
                                uint32_t *bytes_received,
                                uint32_t max_buffer_length)
{
    uint32_t length = 0;

    if (!read_data32(sock_fd, &length)) {
        return false;
    }

    if (length > max_buffer_length) {
        return false;
    }

    if (bytes_received) {
        *bytes_received = length;
    }

    if (length == 0) {
        return true;
    }

    return read_bytes(sock_fd, buffer, length);
}

static bool write_bytes(int sock_fd, const uint8_t *buffer, uint32_t number_of_bytes)
{
    ssize_t number_sent = 0;

    while ((uint32_t)number_sent < number_of_bytes) {
        ssize_t result = send(sock_fd,
                              buffer + number_sent,
                              number_of_bytes - (uint32_t)number_sent,
                              0);
        if (result == -1) {
            return false;
        }
        number_sent += result;
    }

    return true;
}

static bool write_data32(int sock_fd, uint32_t data)
{
    data = htonl(data);
    return write_bytes(sock_fd, (const uint8_t *)&data, sizeof(uint32_t));
}

static bool write_multiple_bytes(int sock_fd,
                                 const uint8_t *buffer,
                                 uint32_t bytes_to_send)
{
    if (!write_data32(sock_fd, bytes_to_send)) {
        return false;
    }

    if (bytes_to_send == 0) {
        return true;
    }

    return write_bytes(sock_fd, buffer, bytes_to_send);
}

int spdm_socket_listen(uint16_t port)
{
    int listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listen_fd < 0) {
        fprintf(stderr, "SOCKET: socket() failed (%d)\n", errno);
        return -1;
    }

    int opt = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        fprintf(stderr, "SOCKET: setsockopt(SO_REUSEADDR) failed (%d)\n", errno);
        close(listen_fd);
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));

    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "SOCKET: bind() failed (%d)\n", errno);
        close(listen_fd);
        return -1;
    }

    if (listen(listen_fd, 3) < 0) {
        fprintf(stderr, "SOCKET: listen() failed (%d)\n", errno);
        close(listen_fd);
        return -1;
    }

    printf("SOCKET: listening on port %u\n", port);
    return listen_fd;
}

int spdm_socket_accept(int listen_fd)
{
    struct sockaddr_in peer;
    socklen_t len = sizeof(peer);
    int client_fd = accept(listen_fd, (struct sockaddr *)&peer, &len);
    if (client_fd < 0) {
        fprintf(stderr, "SOCKET: accept() failed (%d)\n", errno);
        return -1;
    }

    char addr_str[64] = {};
    inet_ntop(AF_INET, &peer.sin_addr, addr_str, sizeof(addr_str));
    printf("SOCKET: accepted connection from %s:%u\n",
           addr_str, ntohs(peer.sin_port));

    return client_fd;
}

bool spdm_socket_recv_frame(int       sock_fd,
                            uint32_t *out_command,
                            uint32_t *out_transport,
                            uint8_t  *payload_buf,
                            uint32_t *inout_payload_size)
{
    uint32_t command = 0;
    uint32_t transport = 0;
    uint32_t bytes_received = 0;

    if (out_command == NULL || out_transport == NULL ||
        payload_buf == NULL || inout_payload_size == NULL) {
        return false;
    }

    if (!read_data32(sock_fd, &command)) {
        return false;
    }

    if (!read_data32(sock_fd, &transport)) {
        return false;
    }

    if (!read_multiple_bytes(sock_fd,
                             payload_buf,
                             &bytes_received,
                             *inout_payload_size)) {
        return false;
    }

    *out_command = command;
    *out_transport = transport;
    *inout_payload_size = bytes_received;

    printf("SOCKET: <<< RECV cmd=0x%08X transport=0x%08X len=%u\n",
           command, transport, bytes_received);
    if (bytes_received > 0) {
        dump_hex16(payload_buf, bytes_received);
    }

    return true;
}

bool spdm_socket_send_frame(int            sock_fd,
                            uint32_t       command,
                            uint32_t       transport,
                            const uint8_t *payload,
                            uint32_t       payload_size)
{
    printf("SOCKET: >>> SEND cmd=0x%08X transport=0x%08X len=%u\n",
           command, transport, payload_size);
    if (payload != NULL && payload_size > 0) {
        dump_hex16(payload, payload_size);
    }

    if (!write_data32(sock_fd, command)) {
        return false;
    }

    if (!write_data32(sock_fd, transport)) {
        return false;
    }

    if (!write_multiple_bytes(sock_fd, payload, payload_size)) {
        return false;
    }

    return true;
}

static bool handle_spdm_session(int sock_fd, doe_device_t *doe_dev)
{
    while (true) {
        uint32_t command = 0;
        uint32_t transport_type = 0;

        uint8_t req_buf[BUF_SIZE];
        uint8_t rsp_buf[BUF_SIZE];
        uint32_t req_size = sizeof(req_buf);
        uint32_t rsp_size = sizeof(rsp_buf);

        if (!spdm_socket_recv_frame(sock_fd, &command, &transport_type, req_buf, &req_size)) {
            fprintf(stderr, "Failed to receive frame from socket (or connection closed)\n");
            return true;
        }

        if (SOCKET_SPDM_COMMAND_SHUTDOWN == command) {
            printf("Received shutdown command. Exiting server.\n");
            return false;
        } else if (SOCKET_SPDM_COMMAND_TEST == command) {
            const char test_buf[] = "Server Hello!";
            memcpy(rsp_buf, test_buf, sizeof(test_buf));
            rsp_size = sizeof(test_buf);
        } else if (SOCKET_SPDM_COMMAND_NORMAL == command) {
            if (SOCKET_TRANSPORT_TYPE_PCI_DOE == transport_type) {
                if (!doe_device_transact(doe_dev, req_buf, req_size, rsp_buf, &rsp_size)) {
                    fprintf(stderr, "DOE transaction failed\n");
                    return true;
                }
            } else {
                fprintf(stderr, "Currently, only PCI DOE transport is supported\n");
                rsp_size = 0;
            }
        } else {
            command = SOCKET_SPDM_COMMAND_UNKOWN;
            rsp_size = 0;
        }

        if (!spdm_socket_send_frame(sock_fd, command, transport_type, rsp_buf, rsp_size)) {
            fprintf(stderr, "Failed to send frame to socket\n");
            return true;
        }
    }
}

int main() // (int argc, char **argv)
{
    doe_device_t doe_dev = {};

    if (!doe_device_init_from_bdf(&doe_dev)) {
        fprintf(stderr, "Failed to init DOE device from BDF 0000:%02X:%01X%01X.0\n", NUM_BUS, NUM_DEV, NUM_FUNC);
        return 1;
    }

    int listen_fd = spdm_socket_listen(host_port);
    if (listen_fd < 0) {
        doe_device_deinit(&doe_dev);
        return 1;
    }

    bool continue_serving = true;

    while (continue_serving) {
        int client_fd = spdm_socket_accept(listen_fd);
        if (client_fd < 0) {
            break;
        }

        continue_serving = handle_spdm_session(client_fd, &doe_dev);

        close(client_fd);
        printf("SOCKET: client disconnected\n");
    }

    close(listen_fd);
    doe_device_deinit(&doe_dev);

    return 0;
}