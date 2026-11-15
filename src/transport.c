/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "transport.h"
#include <linux/qrtr.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
guint16 loc_u16(const guint8 *p) { return p[0]|((guint16)p[1]<<8); }
guint32 loc_u32(const guint8 *p) { return loc_u16(p)|((guint32)loc_u16(p+2)<<16); }
gboolean loc_transport_open(LocTransport *t, int fake_fd)
{
    t->fake=fake_fd>=0;t->local_node=0;
    t->fd=t->fake?fake_fd:socket(AF_QIPCRTR,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
    if(t->fd<0)return FALSE;
    if (t->fake) return fcntl(t->fd,F_SETFL,fcntl(t->fd,F_GETFL)|O_NONBLOCK)>=0;
    /* bind() wants the local node, which getsockname() reports before binding; port 0 autobinds. */
    struct sockaddr_qrtr addr={.sq_family=AF_QIPCRTR}; socklen_t len=sizeof(addr);
    if(getsockname(t->fd,(struct sockaddr *)&addr,&len)<0) {loc_transport_close(t);return FALSE;}
    addr.sq_port=0;
    if(bind(t->fd,(struct sockaddr *)&addr,sizeof(addr))<0) {loc_transport_close(t);return FALSE;}
    t->local_node=addr.sq_node;return TRUE;
}
gboolean loc_transport_send(LocTransport *t, guint32 node, guint32 port, const void *data, gsize size)
{
    ssize_t ret;
    if(t->fake) {
        guint32 header[2]={GUINT32_TO_LE(node),GUINT32_TO_LE(port)};
        struct iovec iov[2]={{header,sizeof(header)},{(void *)data,size}};
        struct msghdr msg={.msg_iov=iov,.msg_iovlen=2};ret=sendmsg(t->fd,&msg,MSG_NOSIGNAL);
        return ret==(ssize_t)(size+sizeof(header));
    }
    struct sockaddr_qrtr addr={.sq_family=AF_QIPCRTR,.sq_node=node,.sq_port=port};
    /* QRTR refuses any flag but MSG_DONTWAIT (EINVAL), MSG_NOSIGNAL included. */
    ret=sendto(t->fd,data,size,MSG_DONTWAIT,(struct sockaddr *)&addr,sizeof(addr));return ret==(ssize_t)size;
}
ssize_t loc_transport_receive(LocTransport *t, guint32 *node, guint32 *port, void *data, gsize size)
{
    if(t->fake) {
        guint8 header[8];struct iovec iov[2]={{header,8},{data,size}};
        struct msghdr msg={.msg_iov=iov,.msg_iovlen=2};ssize_t n=recvmsg(t->fd,&msg,MSG_DONTWAIT);
        if(n<0)return n;
        if(n<8 || (msg.msg_flags&MSG_TRUNC)) {errno=EBADMSG;return -1;}
        *node=loc_u32(header);*port=loc_u32(header+4);return n-8;
    }
    struct sockaddr_qrtr addr; struct iovec iov={data,size};
    struct msghdr msg={.msg_name=&addr,.msg_namelen=sizeof(addr),.msg_iov=&iov,.msg_iovlen=1};
    ssize_t n=recvmsg(t->fd,&msg,MSG_DONTWAIT);
    if(n<0)return n;
    if(msg.msg_flags&MSG_TRUNC) {errno=EBADMSG;return -1;}
    *node=addr.sq_node;*port=addr.sq_port;return n;
}
gboolean loc_transport_lookup(LocTransport *t)
{
    /* Version 2, instance 0. The name server keeps the lookup subscription. */
    guint32 request[5]={GUINT32_TO_LE(10),GUINT32_TO_LE(0x10),GUINT32_TO_LE(2),0,0};
    return loc_transport_send(t,t->local_node,LOC_CTRL,request,sizeof(request));
}
void loc_transport_close(LocTransport *t) { if(t->fd>=0)close(t->fd);t->fd=-1; }
