/**
 * Native WasmFS transport integration for pinned Emscripten 4.0.10.
 * WebSocket transport and socket ABI derived from Emscripten libs (MIT):
 * Copyright 2013 The Emscripten Authors. SPDX-License-Identifier: MIT
 */
const StingWasmLibrary = {
  $StingErrno: function(errno) { this.name = 'ErrnoError'; this.errno = errno; },
  $StingSockets__deps: ['$StingErrno', '$StingPoll', 'sting_socket_fd', 'sting_socket_id'],
  $StingSockets: {
    websocketArgs: {},
    sockets: null,
    sequence: 0,
    callbacks: {},
    on: function(event, callback) { StingSockets.callbacks[event] = callback; },
    emit: function(event, parameter) {
      try { StingSockets.callbacks[event]?.(parameter); }
      finally { StingPoll.schedule(); }
    },
    init: function() {
      if (this.sockets) return;
      this.sockets = new Map();
      this.websocketArgs = Module['websocket'] || {};
      (Module['websocket'] ||= {})['on'] = this.on;
    },
    createSocket: function(family, type, protocol) {
      if (!this.sockets) this.init();
      const flags = type;
      type &= ~({{{ cDefs.SOCK_CLOEXEC }}} | {{{ cDefs.SOCK_NONBLOCK }}});
      if (family !== {{{ cDefs.AF_INET }}}) throw new StingErrno({{{ cDefs.EAFNOSUPPORT }}});
      if (type !== {{{ cDefs.SOCK_STREAM }}} && type !== {{{ cDefs.SOCK_DGRAM }}}) throw new StingErrno({{{ cDefs.EINVAL }}});
      if (protocol && protocol !== (type === {{{ cDefs.SOCK_STREAM }}} ? {{{ cDefs.IPPROTO_TCP }}} : {{{ cDefs.IPPROTO_UDP }}})) throw new StingErrno({{{ cDefs.EPROTONOSUPPORT }}});
      const id = ++this.sequence;
      const sock = {id, family, type, protocol, server: null, error: 0, peers: {}, pending: [], recv_queue: [], sock_ops: this.websocket_sock_ops};
      this.sockets.set(id, sock);
      const fd = _sting_socket_fd(id, flags & {{{ cDefs.SOCK_NONBLOCK }}} ? {{{ cDefs.O_NONBLOCK }}} : 0);
      if (fd < 0) { this.sockets.delete(id); throw new StingErrno(-fd); }
      sock.stream = {fd, flags};
      return sock;
    },
    getSocket: function(fd) {
      const id = _sting_socket_id(fd);
      return id < 0 ? null : this.sockets.get(id);
    },
    websocket_sock_ops: {
      //
      // peers are a small wrapper around a WebSocket to help in
      // emulating dgram sockets
      //
      // these functions aren't actually sock_ops members, but we're
      // abusing the namespace to organize them
      //
      createPeer(sock, addr, port) {
        var ws;

        if (typeof addr == 'object') {
          ws = addr;
          addr = null;
          port = null;
        }

        if (ws) {
          // for sockets that've already connected (e.g. we're the server)
          // we can inspect the _socket property for the address
          if (ws._socket) {
            addr = ws._socket.remoteAddress;
            port = ws._socket.remotePort;
          }
          // if we're just now initializing a connection to the remote,
          // inspect the url property
          else {
            var result = /ws[s]?:\/\/([^:]+):(\d+)/.exec(ws.url);
            if (!result) {
              throw new Error('WebSocket URL must be in the format ws(s)://address:port');
            }
            addr = result[1];
            port = parseInt(result[2], 10);
          }
        } else {
          // create the actual websocket object and connect
          try {
            // The default value is 'ws://' the replace is needed because the compiler replaces '//' comments with '#'
            // comments without checking context, so we'd end up with ws:#, the replace swaps the '#' for '//' again.
            var url = '{{{ WEBSOCKET_URL }}}'.replace('#', '//');
            // Make the WebSocket subprotocol (Sec-WebSocket-Protocol) default to binary if no configuration is set.
            var subProtocols = '{{{ WEBSOCKET_SUBPROTOCOL }}}'; // The default value is 'binary'
            // The default WebSocket options
            var opts = undefined;

#if expectToReceiveOnModule('websocket')
            // Fetch runtime WebSocket URL config.
            if (StingSockets.websocketArgs['url']) {
              url = StingSockets.websocketArgs['url'];
            }
            // Fetch runtime WebSocket subprotocol config.
            if (StingSockets.websocketArgs['subprotocol']) {
              subProtocols = StingSockets.websocketArgs['subprotocol'];
            } else if (StingSockets.websocketArgs['subprotocol'] === null) {
              subProtocols = 'null'
            }
#endif

            if (url === 'ws://' || url === 'wss://') { // Is the supplied URL config just a prefix, if so complete it.
              var parts = addr.split('/');
              url = url + parts[0] + ":" + port + "/" + parts.slice(1).join('/');
            }

            if (subProtocols !== 'null') {
              // The regex trims the string (removes spaces at the beginning and end, then splits the string by
              // <any space>,<any space> into an Array. Whitespace removal is important for Websockify and ws.
              subProtocols = subProtocols.replace(/^ +| +$/g,"").split(/ *, */);

              opts = subProtocols;
            }

#if SOCKET_DEBUG
            dbg(`websocket: connect: ${url}, ${subProtocols.toString()}`);
#endif
            // If node we use the ws library.
            var WebSocketConstructor;
#if ENVIRONMENT_MAY_BE_NODE
            if (ENVIRONMENT_IS_NODE) {
              WebSocketConstructor = /** @type{(typeof WebSocket)} */(require('ws'));
            } else
#endif // ENVIRONMENT_MAY_BE_NODE
            {
              WebSocketConstructor = WebSocket;
            }
            ws = new WebSocketConstructor(url, opts);
            ws.binaryType = 'arraybuffer';
          } catch (e) {
            throw new StingErrno({{{ cDefs.EHOSTUNREACH }}});
          }
        }

#if SOCKET_DEBUG
        dbg(`websocket: adding peer: ${addr}:${port}`);
#endif

        var peer = {
          addr,
          port,
          socket: ws,
          msg_send_queue: []
        };

        StingSockets.websocket_sock_ops.addPeer(sock, peer);
        StingSockets.websocket_sock_ops.handlePeerEvents(sock, peer);

        // if this is a bound dgram socket, send the port number first to allow
        // us to override the ephemeral port reported to us by remotePort on the
        // remote end.
        if (sock.type === {{{ cDefs.SOCK_DGRAM }}} && typeof sock.sport != 'undefined') {
#if SOCKET_DEBUG
          dbg(`websocket: queuing port message (port ${sock.sport})`);
#endif
          peer.msg_send_queue.push(new Uint8Array([
              255, 255, 255, 255,
              'p'.charCodeAt(0), 'o'.charCodeAt(0), 'r'.charCodeAt(0), 't'.charCodeAt(0),
              ((sock.sport & 0xff00) >> 8) , (sock.sport & 0xff)
          ]));
        }

        return peer;
      },
      getPeer(sock, addr, port) {
        return sock.peers[addr + ':' + port];
      },
      addPeer(sock, peer) {
        sock.peers[peer.addr + ':' + peer.port] = peer;
      },
      removePeer(sock, peer) {
        delete sock.peers[peer.addr + ':' + peer.port];
      },
      handlePeerEvents(sock, peer) {
        var first = true;

        var handleOpen = function () {
#if SOCKET_DEBUG
          dbg('websocket: handle open');
#endif

          sock.connecting = false;
          StingSockets.emit('open', sock.stream.fd);

          try {
            var queued = peer.msg_send_queue.shift();
            while (queued) {
#if SOCKET_DEBUG
              dbg(`websocket: sending queued data (${queued.byteLength} bytes): ${new Uint8Array(queued)}`);
#endif
              peer.socket.send(queued);
              queued = peer.msg_send_queue.shift();
            }
          } catch (e) {
            // not much we can do here in the way of proper error handling as we've already
            // lied and said this data was sent. shut it down.
            peer.socket.close();
          }
        };

        function handleMessage(data) {
          if (typeof data == 'string') {
            var encoder = new TextEncoder(); // should be utf-8
            data = encoder.encode(data); // make a typed array from the string
          } else {
            assert(data.byteLength !== undefined); // must receive an ArrayBuffer
            if (data.byteLength == 0) {
              // An empty ArrayBuffer will emit a pseudo disconnect event
              // as recv/recvmsg will return zero which indicates that a socket
              // has performed a shutdown although the connection has not been disconnected yet.
              return;
            }
            data = new Uint8Array(data); // make a typed array view on the array buffer
          }

#if SOCKET_DEBUG
          dbg(`websocket: handle message (${data.byteLength} bytes): ${data}`);
#endif

          // if this is the port message, override the peer's port with it
          var wasfirst = first;
          first = false;
          if (wasfirst &&
              data.length === 10 &&
              data[0] === 255 && data[1] === 255 && data[2] === 255 && data[3] === 255 &&
              data[4] === 'p'.charCodeAt(0) && data[5] === 'o'.charCodeAt(0) && data[6] === 'r'.charCodeAt(0) && data[7] === 't'.charCodeAt(0)) {
            // update the peer's port and it's key in the peer map
            var newport = ((data[8] << 8) | data[9]);
            StingSockets.websocket_sock_ops.removePeer(sock, peer);
            peer.port = newport;
            StingSockets.websocket_sock_ops.addPeer(sock, peer);
            return;
          }

          sock.recv_queue.push({ addr: peer.addr, port: peer.port, data: data });
          StingSockets.emit('message', sock.stream.fd);
        };

        if (ENVIRONMENT_IS_NODE) {
          peer.socket.on('open', handleOpen);
          peer.socket.on('message', function(data, isBinary) {
            if (!isBinary) {
              return;
            }
            handleMessage((new Uint8Array(data)).buffer); // copy from node Buffer -> ArrayBuffer
          });
          peer.socket.on('close', function() {
            StingSockets.emit('close', sock.stream.fd);
          });
          peer.socket.on('error', function(error) {
            // Although the ws library may pass errors that may be more descriptive than
            // ECONNREFUSED they are not necessarily the expected error code e.g.
            // ENOTFOUND on getaddrinfo seems to be node.js specific, so using ECONNREFUSED
            // is still probably the most useful thing to do.
            sock.error = {{{ cDefs.ECONNREFUSED }}}; // Used in getsockopt for SOL_SOCKET/SO_ERROR test.
            StingSockets.emit('error', [sock.stream.fd, sock.error, 'ECONNREFUSED: Connection refused']);
            // don't throw
          });
        } else {
          peer.socket.onopen = handleOpen;
          peer.socket.onclose = function() {
            StingSockets.emit('close', sock.stream.fd);
          };
          peer.socket.onmessage = function peer_socket_onmessage(event) {
            handleMessage(event.data);
          };
          peer.socket.onerror = function(error) {
            // The WebSocket spec only allows a 'simple event' to be thrown on error,
            // so we only really know as much as ECONNREFUSED.
            sock.error = {{{ cDefs.ECONNREFUSED }}}; // Used in getsockopt for SOL_SOCKET/SO_ERROR test.
            StingSockets.emit('error', [sock.stream.fd, sock.error, 'ECONNREFUSED: Connection refused']);
          };
        }
      },

      //
      // actual sock ops
      //
      poll(sock) {
        if (sock.type === {{{ cDefs.SOCK_STREAM }}} && sock.server) {
          // listen sockets should only say they're available for reading
          // if there are pending clients.
          return sock.pending.length ? ({{{ cDefs.POLLRDNORM }}} | {{{ cDefs.POLLIN }}}) : 0;
        }

        var mask = 0;
        var dest = sock.type === {{{ cDefs.SOCK_STREAM }}} ?  // we only care about the socket state for connection-based sockets
          StingSockets.websocket_sock_ops.getPeer(sock, sock.daddr, sock.dport) :
          null;

        if (sock.recv_queue.length ||
            (sock.type === {{{ cDefs.SOCK_STREAM }}} && !dest) ||
            (dest && dest.socket.readyState === dest.socket.CLOSING) ||
            (dest && dest.socket.readyState === dest.socket.CLOSED)) {  // let recv return 0 once closed
          mask |= ({{{ cDefs.POLLRDNORM }}} | {{{ cDefs.POLLIN }}});
        }

        if (!dest ||  // connection-less sockets are always ready to write
            (dest && dest.socket.readyState === dest.socket.OPEN)) {
          mask |= {{{ cDefs.POLLOUT }}};
        }

        if ((dest && dest.socket.readyState === dest.socket.CLOSING) ||
            (dest && dest.socket.readyState === dest.socket.CLOSED)) {
          // When an non-blocking connect fails mark the socket as writable.
          // Its up to the calling code to then use getsockopt with SO_ERROR to
          // retrieve the error.
          // See https://man7.org/linux/man-pages/man2/connect.2.html
          if (sock.connecting) {
            mask |= {{{ cDefs.POLLOUT }}};
          } else  {
            mask |= {{{ cDefs.POLLHUP }}};
          }
        }

        if (sock.error) mask |= {{{ cDefs.POLLERR }}};
        if (sock.readClosed) mask |= {{{ cDefs.POLLIN }}};
        if (sock.writeClosed) mask |= {{{ cDefs.POLLERR }}};
        return mask;
      },
      ioctl(sock, request, arg) {
        switch (request) {
          case {{{ cDefs.FIONREAD }}}:
            var bytes = 0;
            if (sock.recv_queue.length) {
              bytes = sock.recv_queue[0].data.length;
            }
            {{{ makeSetValue('arg', '0', 'bytes', 'i32') }}};
            return 0;
          default:
            return {{{ cDefs.EINVAL }}};
        }
      },
      close(sock) {
        // if we've spawned a listen server, close it
        if (sock.server) {
          try {
            sock.server.close();
          } catch (e) {
          }
          sock.server = null;
        }
        // close any peer connections
        for (var peer of Object.values(sock.peers)) {
          try {
            peer.socket.close();
          } catch (e) {
          }
          StingSockets.websocket_sock_ops.removePeer(sock, peer);
        }
        return 0;
      },
      bind(sock, addr, port) {
        if (typeof sock.saddr != 'undefined' || typeof sock.sport != 'undefined') {
          throw new StingErrno({{{ cDefs.EINVAL }}});  // already bound
        }
        sock.saddr = addr;
        sock.sport = port;
        // in order to emulate dgram sockets, we need to launch a listen server when
        // binding on a connection-less socket
        // note: this is only required on the server side
        if (sock.type === {{{ cDefs.SOCK_DGRAM }}}) {
          // close the existing server if it exists
          if (sock.server) {
            sock.server.close();
            sock.server = null;
          }
          // swallow error operation not supported error that occurs when binding in the
          // browser where this isn't supported
          try {
            sock.sock_ops.listen(sock, 0);
          } catch (e) {
            if (!(e.name === 'ErrnoError')) throw e;
            if (e.errno !== {{{ cDefs.EOPNOTSUPP }}}) throw e;
          }
        }
      },
      connect(sock, addr, port) {
        if (sock.server) {
          throw new StingErrno({{{ cDefs.EOPNOTSUPP }}});
        }

        // TODO autobind
        // if (!sock.addr && sock.type == {{{ cDefs.SOCK_DGRAM }}}) {
        // }

        // early out if we're already connected / in the middle of connecting
        if (typeof sock.daddr != 'undefined' && typeof sock.dport != 'undefined') {
          var dest = StingSockets.websocket_sock_ops.getPeer(sock, sock.daddr, sock.dport);
          if (dest) {
            if (dest.socket.readyState === dest.socket.CONNECTING) {
              throw new StingErrno({{{ cDefs.EALREADY }}});
            } else {
              throw new StingErrno({{{ cDefs.EISCONN }}});
            }
          }
        }

        // add the socket to our peer list and set our
        // destination address / port to match
        var peer = StingSockets.websocket_sock_ops.createPeer(sock, addr, port);
        sock.daddr = peer.addr;
        sock.dport = peer.port;

        // because we cannot synchronously block to wait for the WebSocket
        // connection to complete, we return here pretending that the connection
        // was a success.
        sock.connecting = true;
      },
      listen(sock, backlog) {
        if (!ENVIRONMENT_IS_NODE) {
          throw new StingErrno({{{ cDefs.EOPNOTSUPP }}});
        }
#if ENVIRONMENT_MAY_BE_NODE
        if (sock.server) {
           throw new StingErrno({{{ cDefs.EINVAL }}});  // already listening
        }
        var WebSocketServer = require('ws').Server;
        var host = sock.saddr;
#if SOCKET_DEBUG
        dbg(`websocket: listen: ${host}:${sock.sport}`);
#endif
        sock.server = new WebSocketServer({
          host,
          port: sock.sport
          // TODO support backlog
        });
        StingSockets.emit('listen', sock.stream.fd); // Send Event with listen fd.

        sock.server.on('connection', function(ws) {
#if SOCKET_DEBUG
          dbg(`websocket: received connection from: ${ws._socket.remoteAddress}:${ws._socket.remotePort}`);
#endif
          if (sock.type === {{{ cDefs.SOCK_STREAM }}}) {
            var newsock = StingSockets.createSocket(sock.family, sock.type, sock.protocol);

            // create a peer on the new socket
            var peer = StingSockets.websocket_sock_ops.createPeer(newsock, ws);
            newsock.daddr = peer.addr;
            newsock.dport = peer.port;

            // push to queue for accept to pick up
            sock.pending.push(newsock);
            StingSockets.emit('connection', newsock.stream.fd);
          } else {
            // create a peer on the listen socket so calling sendto
            // with the listen socket and an address will resolve
            // to the correct client
            StingSockets.websocket_sock_ops.createPeer(sock, ws);
            StingSockets.emit('connection', sock.stream.fd);
          }
        });
        sock.server.on('close', function() {
          StingSockets.emit('close', sock.stream.fd);
          sock.server = null;
        });
        sock.server.on('error', function(error) {
          // Although the ws library may pass errors that may be more descriptive than
          // ECONNREFUSED they are not necessarily the expected error code e.g.
          // ENOTFOUND on getaddrinfo seems to be node.js specific, so using EHOSTUNREACH
          // is still probably the most useful thing to do. This error shouldn't
          // occur in a well written app as errors should get trapped in the compiled
          // app's own getaddrinfo call.
          sock.error = {{{ cDefs.EHOSTUNREACH }}}; // Used in getsockopt for SOL_SOCKET/SO_ERROR test.
          StingSockets.emit('error', [sock.stream.fd, sock.error, 'EHOSTUNREACH: Host is unreachable']);
          // don't throw
        });
#endif // ENVIRONMENT_MAY_BE_NODE
      },
      accept(listensock) {
        if (!listensock.server || !listensock.pending.length) {
          throw new StingErrno({{{ cDefs.EINVAL }}});
        }
        var newsock = listensock.pending.shift();
        newsock.stream.flags = listensock.stream.flags;
        return newsock;
      },
      getname(sock, peer) {
        var addr, port;
        if (peer) {
          if (sock.daddr === undefined || sock.dport === undefined) {
            throw new StingErrno({{{ cDefs.ENOTCONN }}});
          }
          addr = sock.daddr;
          port = sock.dport;
        } else {
          // TODO saddr and sport will be set for bind()'d UDP sockets, but what
          // should we be returning for TCP sockets that've been connect()'d?
          addr = sock.saddr || 0;
          port = sock.sport || 0;
        }
        return { addr, port };
      },
      sendmsg(sock, buffer, offset, length, addr, port) {
        if (sock.writeClosed) throw new StingErrno({{{ cDefs.EPIPE }}});
        if (sock.type === {{{ cDefs.SOCK_DGRAM }}}) {
          // connection-less sockets will honor the message address,
          // and otherwise fall back to the bound destination address
          if (addr === undefined || port === undefined) {
            addr = sock.daddr;
            port = sock.dport;
          }
          // if there was no address to fall back to, error out
          if (addr === undefined || port === undefined) {
            throw new StingErrno({{{ cDefs.EDESTADDRREQ }}});
          }
        } else {
          // connection-based sockets will only use the bound
          addr = sock.daddr;
          port = sock.dport;
        }

        // find the peer for the destination address
        var dest = StingSockets.websocket_sock_ops.getPeer(sock, addr, port);

        // early out if not connected with a connection-based socket
        if (sock.type === {{{ cDefs.SOCK_STREAM }}}) {
          if (!dest || dest.socket.readyState === dest.socket.CLOSING || dest.socket.readyState === dest.socket.CLOSED) {
            throw new StingErrno({{{ cDefs.ENOTCONN }}});
#if SOCKET_DEBUG
          } else if (dest.socket.readyState === dest.socket.CONNECTING) {
            dbg('socket sendmsg called while socket is still connecting.');
#endif
          }
        }

        var source = ArrayBuffer.isView(buffer)
          ? new Uint8Array(buffer.buffer, buffer.byteOffset + offset, length)
          : new Uint8Array(buffer, offset, length);
        var data = new Uint8Array(source).buffer;

        // if we don't have a cached connectionless UDP datagram connection, or
        // the TCP socket is still connecting, queue the message to be sent upon
        // connect, and lie, saying the data was sent now.
        if (!dest || dest.socket.readyState !== dest.socket.OPEN) {
          // if we're not connected, open a new connection
          if (sock.type === {{{ cDefs.SOCK_DGRAM }}}) {
            if (!dest || dest.socket.readyState === dest.socket.CLOSING || dest.socket.readyState === dest.socket.CLOSED) {
              dest = StingSockets.websocket_sock_ops.createPeer(sock, addr, port);
            }
          }
#if SOCKET_DEBUG
          dbg(`websocket: queuing (${length} bytes): ${new Uint8Array(data)}`);
#endif
          dest.msg_send_queue.push(data);
          return length;
        }

        try {
#if SOCKET_DEBUG
          dbg(`websocket: send (${length} bytes): ${new Uint8Array(data)}`);
#endif
          // send the actual data
          dest.socket.send(data);
          return length;
        } catch (e) {
          throw new StingErrno({{{ cDefs.EINVAL }}});
        }
      },
      recvmsg(sock, length) {
        if (sock.readClosed || !length) return null;
        // http://pubs.opengroup.org/onlinepubs/7908799/xns/recvmsg.html
        if (sock.type === {{{ cDefs.SOCK_STREAM }}} && sock.server) {
          // tcp servers should not be recv()'ing on the listen socket
          throw new StingErrno({{{ cDefs.ENOTCONN }}});
        }

        var queued = sock.recv_queue.shift();
        if (!queued) {
          if (sock.type === {{{ cDefs.SOCK_STREAM }}}) {
            var dest = StingSockets.websocket_sock_ops.getPeer(sock, sock.daddr, sock.dport);

            if (!dest) {
              // if we have a destination address but are not connected, error out
              throw new StingErrno({{{ cDefs.ENOTCONN }}});
            }
            if (dest.socket.readyState === dest.socket.CLOSING || dest.socket.readyState === dest.socket.CLOSED) {
              // return null if the socket has closed
              return null;
            }
            // else, our socket is in a valid state but truly has nothing available
            throw new StingErrno({{{ cDefs.EAGAIN }}});
          }
          throw new StingErrno({{{ cDefs.EAGAIN }}});
        }

        // queued.data will be an ArrayBuffer if it's unadulterated, but if it's
        // requeued TCP data it'll be an ArrayBufferView
        var queuedLength = queued.data.byteLength || queued.data.length;
        var queuedOffset = queued.data.byteOffset || 0;
        var queuedBuffer = queued.data.buffer || queued.data;
        var bytesRead = Math.min(length, queuedLength);
        var res = {
          buffer: new Uint8Array(queuedBuffer, queuedOffset, bytesRead),
          addr: queued.addr,
          port: queued.port
        };

#if SOCKET_DEBUG
        dbg(`websocket: read (${bytesRead} bytes): ${res.buffer}`);
#endif

        // push back any unread data for TCP connections
        if (sock.type === {{{ cDefs.SOCK_STREAM }}} && bytesRead < queuedLength) {
          var bytesRemaining = queuedLength - bytesRead;
#if SOCKET_DEBUG
          dbg(`websocket: read: put back ${bytesRemaining} bytes`);
#endif
          queued.data = new Uint8Array(queuedBuffer, queuedOffset + bytesRead, bytesRemaining);
          sock.recv_queue.unshift(queued);
        }

        return res;
      }
    }
  },

  $getSocketFromFD__deps: ['$StingSockets', '$StingErrno'],
  $getSocketFromFD: (fd) => {
    var socket = StingSockets.getSocket(fd);
    if (!socket) throw new StingErrno({{{ cDefs.EBADF }}});
#if SYSCALL_DEBUG
    dbg(`    (socket: "${socket.path}")`);
#endif
    return socket;
  },
  $getSocketAddress__deps: ['$readSockaddr', '$StingErrno', '$DNS'],
  $getSocketAddress: (addrp, addrlen) => {
    var info = readSockaddr(addrp, addrlen);
    if (info.errno) throw new StingErrno(info.errno);
    info.addr = DNS.lookup_addr(info.addr) || info.addr;
#if SYSCALL_DEBUG
    dbg('    (socketaddress: "' + [info.addr, info.port] + '")');
#endif
    return info;
  },
  __syscall_socket__deps: ['$StingSockets'],
  __syscall_socket: (domain, type, protocol) => {
    var sock = StingSockets.createSocket(domain, type, protocol);
#if ASSERTIONS
    assert(sock.stream.fd >= 0);
#endif
    return sock.stream.fd;
  },
  __syscall_getsockname__deps: ['$getSocketFromFD', '$writeSockaddr', '$DNS'],
  __syscall_getsockname: (fd, addr, addrlen, d1, d2, d3) => {
    var sock = getSocketFromFD(fd);
    // TODO: sock.saddr should never be undefined, see TODO in websocket_sock_ops.getname
    var errno = writeSockaddr(addr, sock.family, DNS.lookup_name(sock.saddr || '0.0.0.0'), sock.sport, addrlen);
#if ASSERTIONS
    assert(!errno);
#endif
    return 0;
  },
  __syscall_getpeername__deps: ['$getSocketFromFD', '$writeSockaddr', '$DNS'],
  __syscall_getpeername: (fd, addr, addrlen, d1, d2, d3) => {
    var sock = getSocketFromFD(fd);
    if (!sock.daddr) {
      return -{{{ cDefs.ENOTCONN }}}; // The socket is not connected.
    }
    var errno = writeSockaddr(addr, sock.family, DNS.lookup_name(sock.daddr), sock.dport, addrlen);
#if ASSERTIONS
    assert(!errno);
#endif
    return 0;
  },
  __syscall_connect__deps: ['$getSocketFromFD', '$getSocketAddress'],
  __syscall_connect: (fd, addr, addrlen, d1, d2, d3) => {
    var sock = getSocketFromFD(fd);
    var info = getSocketAddress(addr, addrlen);
    sock.sock_ops.connect(sock, info.addr, info.port);
    return 0;
  },
  __syscall_shutdown__deps: ['$getSocketFromFD'],
  __syscall_shutdown: (fd, how) => {
    var sock = getSocketFromFD(fd);
    if (how < 0 || how > 2) return -{{{ cDefs.EINVAL }}};
    if (how === 0 || how === 2) { sock.readClosed = true; sock.recv_queue.length = 0; }
    if (how === 1 || how === 2) sock.writeClosed = true;
    if (how === 2) sock.sock_ops.close(sock);
    StingPoll.schedule();
    return 0;
  },
  __syscall_accept4__deps: ['$getSocketFromFD', '$writeSockaddr', '$DNS'],
  __syscall_accept4: (fd, addr, addrlen, flags, d1, d2) => {
    var sock = getSocketFromFD(fd);
    var newsock = sock.sock_ops.accept(sock);
    if (addr) {
      var errno = writeSockaddr(addr, newsock.family, DNS.lookup_name(newsock.daddr), newsock.dport, addrlen);
#if ASSERTIONS
      assert(!errno);
#endif
    }
    return newsock.stream.fd;
  },
  __syscall_bind__deps: ['$getSocketFromFD', '$getSocketAddress'],
  __syscall_bind: (fd, addr, addrlen, d1, d2, d3) => {
    var sock = getSocketFromFD(fd);
    var info = getSocketAddress(addr, addrlen);
    sock.sock_ops.bind(sock, info.addr, info.port);
    return 0;
  },
  __syscall_listen__deps: ['$getSocketFromFD'],
  __syscall_listen: (fd, backlog) => {
    var sock = getSocketFromFD(fd);
    sock.sock_ops.listen(sock, backlog);
    return 0;
  },
  __syscall_recvfrom__deps: ['$getSocketFromFD', '$writeSockaddr', '$DNS'],
  __syscall_recvfrom: (fd, buf, len, flags, addr, addrlen) => {
    var sock = getSocketFromFD(fd);
    var msg = sock.sock_ops.recvmsg(sock, len);
    if (!msg) return 0; // socket is closed
    if (addr) {
      var errno = writeSockaddr(addr, sock.family, DNS.lookup_name(msg.addr), msg.port, addrlen);
#if ASSERTIONS
      assert(!errno);
#endif
    }
    HEAPU8.set(msg.buffer, buf);
    return msg.buffer.byteLength;
  },
  __syscall_sendto__deps: ['$getSocketFromFD', '$getSocketAddress'],
  __syscall_sendto: (fd, message, length, flags, addr, addr_len) => {
    var sock = getSocketFromFD(fd);
    if (!addr) {
      // send, no address provided
      return sock.sock_ops.sendmsg(sock, HEAPU8, message, length);
    }
    var dest = getSocketAddress(addr, addr_len);
    // sendto an address
    return sock.sock_ops.sendmsg(sock, HEAP8, message, length, dest.addr, dest.port);
  },
  __syscall_getsockopt__deps: ['$getSocketFromFD'],
  __syscall_getsockopt: (fd, level, optname, optval, optlen, d1) => {
    var sock = getSocketFromFD(fd);
    // Minimal getsockopt aimed at resolving https://github.com/emscripten-core/emscripten/issues/2211
    // so only supports SOL_SOCKET with SO_ERROR.
    if (level === {{{ cDefs.SOL_SOCKET }}}) {
      if (optname === {{{ cDefs.SO_ERROR }}}) {
        {{{ makeSetValue('optval', 0, 'sock.error', 'i32') }}};
        {{{ makeSetValue('optlen', 0, 4, 'i32') }}};
        sock.error = null; // Clear the error (The SO_ERROR option obtains and then clears this field).
        return 0;
      }
    }
    return -{{{ cDefs.ENOPROTOOPT }}}; // The option is unknown at the level indicated.
  },
  __syscall_sendmsg__deps: ['$getSocketFromFD', '$getSocketAddress'],
  __syscall_sendmsg: (fd, message, flags, d1, d2, d3) => {
    var sock = getSocketFromFD(fd);
    var iov = {{{ makeGetValue('message', C_STRUCTS.msghdr.msg_iov, '*') }}};
    var num = {{{ makeGetValue('message', C_STRUCTS.msghdr.msg_iovlen, 'i32') }}};
    // read the address and port to send to
    var addr, port;
    var name = {{{ makeGetValue('message', C_STRUCTS.msghdr.msg_name, '*') }}};
    var namelen = {{{ makeGetValue('message', C_STRUCTS.msghdr.msg_namelen, 'i32') }}};
    if (name) {
      var info = getSocketAddress(name, namelen);
      port = info.port;
      addr = info.addr;
    }
    // concatenate scatter-gather arrays into one message buffer
    var total = 0;
    for (var i = 0; i < num; i++) {
      total += {{{ makeGetValue('iov', `(${C_STRUCTS.iovec.__size__} * i) + ${C_STRUCTS.iovec.iov_len}`, 'i32') }}};
    }
    var view = new Uint8Array(total);
    var offset = 0;
    for (var i = 0; i < num; i++) {
      var iovbase = {{{ makeGetValue('iov', `(${C_STRUCTS.iovec.__size__} * i) + ${C_STRUCTS.iovec.iov_base}`, '*') }}};
      var iovlen = {{{ makeGetValue('iov', `(${C_STRUCTS.iovec.__size__} * i) + ${C_STRUCTS.iovec.iov_len}`, 'i32') }}};
      view.set(HEAPU8.subarray(iovbase, iovbase + iovlen), offset);
      offset += iovlen;
    }
    // write the buffer
    return sock.sock_ops.sendmsg(sock, view, 0, total, addr, port);
  },
  __syscall_recvmsg__deps: ['$getSocketFromFD', '$writeSockaddr', '$DNS'],
  __syscall_recvmsg: (fd, message, flags, d1, d2, d3) => {
    var sock = getSocketFromFD(fd);
    var iov = {{{ makeGetValue('message', C_STRUCTS.msghdr.msg_iov, '*') }}};
    var num = {{{ makeGetValue('message', C_STRUCTS.msghdr.msg_iovlen, 'i32') }}};
    // get the total amount of data we can read across all arrays
    var total = 0;
    for (var i = 0; i < num; i++) {
      total += {{{ makeGetValue('iov', `(${C_STRUCTS.iovec.__size__} * i) + ${C_STRUCTS.iovec.iov_len}`, 'i32') }}};
    }
    // try to read total data
    var msg = sock.sock_ops.recvmsg(sock, total);
    if (!msg) return 0; // socket is closed

    // TODO honor flags:
    // MSG_OOB
    // Requests out-of-band data. The significance and semantics of out-of-band data are protocol-specific.
    // MSG_PEEK
    // Peeks at the incoming message.
    // MSG_WAITALL
    // Requests that the function block until the full amount of data requested can be returned. The function may return a smaller amount of data if a signal is caught, if the connection is terminated, if MSG_PEEK was specified, or if an error is pending for the socket.

    // write the source address out
    var name = {{{ makeGetValue('message', C_STRUCTS.msghdr.msg_name, '*') }}};
    if (name) {
      var errno = writeSockaddr(name, sock.family, DNS.lookup_name(msg.addr), msg.port);
#if ASSERTIONS
      assert(!errno);
#endif
    }
    // write the buffer out to the scatter-gather arrays
    var bytesRead = 0;
    var bytesRemaining = msg.buffer.byteLength;
    for (var i = 0; bytesRemaining > 0 && i < num; i++) {
      var iovbase = {{{ makeGetValue('iov', `(${C_STRUCTS.iovec.__size__} * i) + ${C_STRUCTS.iovec.iov_base}`, '*') }}};
      var iovlen = {{{ makeGetValue('iov', `(${C_STRUCTS.iovec.__size__} * i) + ${C_STRUCTS.iovec.iov_len}`, 'i32') }}};
      if (!iovlen) {
        continue;
      }
      var length = Math.min(iovlen, bytesRemaining);
      var buf = msg.buffer.subarray(bytesRead, bytesRead + length);
      HEAPU8.set(buf, iovbase);
      bytesRead += length;
      bytesRemaining -= length;
    }

    // TODO set msghdr.msg_flags
    // MSG_EOR
    // End of record was received (if supported by the protocol).
    // MSG_OOB
    // Out-of-band data was received.
    // MSG_TRUNC
    // Normal data was truncated.
    // MSG_CTRUNC

    return bytesRead;
  },

  $StingLazyFiles__deps: ['$StingPoll', 'malloc', 'free',
    'sting_fs_lazy_begin', 'sting_fs_lazy_complete', 'sting_fs_lazy_release'],
  $StingLazyFiles: {
    files: null,
    paths: null,
    closed: false,
    register: function(path, descriptor) {
      if (this.closed) throw new Error('WasmFS runtime closed');
      if (!this.files) { this.files = []; this.paths = new Map(); }
      if (this.paths.has(path)) throw new Error('Duplicate lazy file: ' + path);
      const record = {
        id: this.files.length, token: 0, path: path, url: descriptor.url,
        bytes: descriptor.bytes, started: false, finished: false, leased: false,
        controller: null, resolve: null, promise: null,
      };
      record.promise = new Promise(function(resolve) { record.resolve = resolve; });
      this.files.push(record);
      this.paths.set(path, record);
      return record;
    },
    finish: function(record, pointer, length, error) {
      if (record.finished) { if (pointer) _free(pointer); return; }
      record.finished = true;
      const result = _sting_fs_lazy_complete(record.token, pointer, length, error);
      record.resolve(result);
      record.resolve = null;
    },
    fetchFile: async function(record) {
      try {
        let bytes;
        let error = -{{{ cDefs.EIO }}};
        try {
          const response = await fetch(record.url, {
            credentials: 'same-origin', signal: record.controller.signal,
          });
          if (response.ok) bytes = new Uint8Array(await response.arrayBuffer());
        } catch (cause) {
          // File I/O reports transport failure through libc, never partial data.
          error = cause.name === 'AbortError' ? -{{{ cDefs.EINTR }}} : -{{{ cDefs.EIO }}};
        }
        if (record.finished) return;
        let pointer = 0;
        if (bytes?.byteLength === record.bytes) {
          pointer = _malloc(Math.max(1, bytes.length)) >>> 0;
          if (pointer) { HEAPU8.set(bytes, pointer); error = 0; }
          else error = -{{{ cDefs.ENOMEM }}};
        }
        StingLazyFiles.finish(record, pointer, bytes?.length || 0, error);
      } finally {
        record.controller = null;
        {{{ runtimeKeepalivePop() }}}
      }
    },
    request: function(id, token) {
      if (this.closed) return -{{{ cDefs.EINTR }}};
      const record = this.files?.[id];
      if (!record || record.token !== (token >>> 0)) return -{{{ cDefs.EINVAL }}};
      record.started = true;
      record.controller = new AbortController();
      {{{ runtimeKeepalivePush() }}}
      this.fetchFile(record);
      return 0;
    },
    prepare: async function(path) {
      if (this.closed) return -{{{ cDefs.EINTR }}};
      const record = this.paths?.get(path);
      if (!record) return 0;
      const error = _sting_fs_lazy_begin(record.token);
      return error < 0 ? error : await record.promise;
    },
    close: function() {
      if (this.closed) return;
      this.closed = true;
      if (!this.files) return;
      for (const record of this.files) {
        if (!record.finished) {
          record.controller?.abort();
          if (record.started) this.finish(record, 0, 0, -{{{ cDefs.EINTR }}});
          else {
            record.finished = true;
            record.resolve(-{{{ cDefs.EINTR }}});
            record.resolve = null;
          }
        }
        if (record.leased) {
          record.leased = false;
          _sting_fs_lazy_release(record.token);
        }
      }
    },
  },
  sting_lazy_request__deps: ['$StingLazyFiles'],
  sting_lazy_request__proxy: 'sync',
  sting_lazy_request: function(id, token) { return StingLazyFiles.request(id, token); },
  $StingFS__deps: ['$UTF8ToString', '$stringToUTF8', '$lengthBytesUTF8', '$StingLazyFiles', 'malloc', 'free',
    'sting_fs_install', 'sting_fs_open', 'sting_fs_close', 'sting_fs_mkdir', 'sting_fs_chmod',
    'sting_fs_size', 'sting_fs_buffer', 'sting_fs_read', 'sting_fs_unlink', 'sting_fs_lazy_install'],
  $StingFS: {
    check: function(result) {
      if (result < 0) {
        const error = new Error('WasmFS error ' + (-result));
        error.errno = -result;
        throw error;
      }
      return result;
    },
    path: function(path, callback) {
      const size = lengthBytesUTF8(path) + 1;
      const pointer = _malloc(size) >>> 0;
      if (!pointer) throw new Error('WasmFS path allocation failed');
      try { stringToUTF8(path, pointer, size); return callback(pointer); }
      finally { _free(pointer); }
    },
    writeFile: function(path, input, options) {
      const bytes = typeof input === 'string' ? new TextEncoder().encode(input)
        : input instanceof Uint8Array ? input : new Uint8Array(input);
      const pointer = _malloc(Math.max(1, bytes.length)) >>> 0;
      if (!pointer) throw new Error('WasmFS file allocation failed');
      HEAPU8.set(bytes, pointer);
      // Ownership crosses once into native storage; no second file-data copy.
      // The source remains independent so callers can erase entropy buffers.
      let adopted = false;
      try {
        return StingFS.path(path, function(name) {
          adopted = true;
          return StingFS.check(_sting_fs_install(name, pointer, bytes.length,
            options?.mode ?? 0o644, options?.immutable ? 1 : 0));
        });
      } finally { if (!adopted) _free(pointer); }
    },
    lazyFile: function(path, descriptor, options) {
      const record = StingLazyFiles.register(path, descriptor);
      record.token = StingFS.path(path, function(name) {
        return _sting_fs_lazy_install(name, descriptor.bytes, options?.mode ?? 0o444, record.id);
      }) >>> 0;
      if (!record.token) throw new Error('WasmFS lazy file installation failed: ' + path);
      record.leased = true;
    },
    readFile: async function(path) {
      StingFS.check(await StingLazyFiles.prepare(path));
      if (StingLazyFiles.closed) StingFS.check(-{{{ cDefs.EINTR }}});
      return StingFS.path(path, function(name) {
        const fd = StingFS.check(_sting_fs_open(name));
        try {
          const size = StingFS.check(_sting_fs_size(fd));
          const pointer = _sting_fs_buffer(fd) >>> 0;
          if (pointer) {
            // One frozen-disk copy directly from native shared storage into a
            // transferable ArrayBuffer, never SharedArrayBuffer.prototype.slice.
            const copy = new Uint8Array(size);
            copy.set(HEAPU8.subarray(pointer, pointer + size));
            return copy;
          }
          const scratch = _malloc(Math.max(1, size)) >>> 0;
          if (!scratch) throw new Error('WasmFS read allocation failed');
          try {
            let offset = 0;
            while (offset < size) {
              const count = StingFS.check(_sting_fs_read(fd, scratch + offset, size - offset));
              if (!count) throw new Error('WasmFS file shortened during read');
              offset += count;
            }
            const copy = new Uint8Array(size);
            copy.set(HEAPU8.subarray(scratch, scratch + size));
            return copy;
          } finally { _free(scratch); }
        } finally { StingFS.check(_sting_fs_close(fd)); }
      });
    },
    mkdir: function(path, mode) {
      return StingFS.path(path, function(name) {
        const result = _sting_fs_mkdir(name, mode ?? 0o755);
        if (result !== -{{{ cDefs.EEXIST }}}) StingFS.check(result);
      });
    },
    chmod: function(path, mode) {
      return StingFS.path(path, function(name) { StingFS.check(_sting_fs_chmod(name, mode)); });
    },
    unlink: function(path) {
      return StingFS.path(path, function(name) { StingFS.check(_sting_fs_unlink(name)); });
    },
    close: function() { StingLazyFiles.close(); },
  },
  $StingFS__postset: function() { addAtInit("if (!ENVIRONMENT_IS_PTHREAD) Module['stingFS'] = StingFS;"); },
  $StingTTY__deps: ['$StingPoll', 'raise'],
  $StingTTY: {
    subscriptions: null,
    eof: 0,
    init: function() {
      const tty = Module['pty'];
      if (!tty) throw new Error('QEMU requires the real xterm PTY slave');
      this.subscriptions = [
        tty.onReadable(function() {
          if (!tty.readable) ++StingTTY.eof;
          StingPoll.schedule();
        }),
        tty.onWritable(function() { StingPoll.schedule(); }),
        tty.onSignal(function(name) {
          const signals = {SIGINT: 2, SIGQUIT: 3, SIGTSTP: 20, SIGWINCH: 28};
          const code = signals[name];
          if (code) _raise(code);
          StingPoll.cancelAll();
        }),
      ];
    },
    close: function() {
      if (!this.subscriptions) return;
      for (const subscription of this.subscriptions) subscription.dispose();
      this.subscriptions = null;
    },
  },
  sting_tty_op__deps: ['$StingTTY'],
  sting_tty_op__proxy: 'sync',
  sting_tty_op: function(operation, pointer, length) {
    const tty = Module['pty'];
    switch (operation) {
      case 0: {
        const bytes = tty.read(length);
        if (!bytes.length && StingTTY.eof) { --StingTTY.eof; return 0; }
        if (length && !bytes.length) return -{{{ cDefs.EAGAIN }}};
        HEAPU8.set(bytes, pointer);
        return bytes.length;
      }
      case 1:
        if (!tty.writable) return -{{{ cDefs.EAGAIN }}};
        // xterm-pty's Slave.write uses Array.concat, which cannot consume a
        // typed array; this conversion is required by the actual PTY API.
        tty.write(Array.from(HEAPU8.subarray(pointer, pointer + length)));
        return length;
      case 2: return (tty.readable || StingTTY.eof ? {{{ cDefs.POLLIN }}} : 0) | (tty.writable ? {{{ cDefs.POLLOUT }}} : 0);
      case {{{ cDefs.TCGETS }}}: {
        const data = tty.ioctl('TCGETS');
        {{{ makeSetValue('pointer', C_STRUCTS.termios.c_iflag, 'data.iflag', 'i32') }}};
        {{{ makeSetValue('pointer', C_STRUCTS.termios.c_oflag, 'data.oflag', 'i32') }}};
        {{{ makeSetValue('pointer', C_STRUCTS.termios.c_cflag, 'data.cflag', 'i32') }}};
        {{{ makeSetValue('pointer', C_STRUCTS.termios.c_lflag, 'data.lflag', 'i32') }}};
        for (let index = 0; index < {{{ cDefs.NCCS }}}; ++index) {
          {{{ makeSetValue('pointer + index', C_STRUCTS.termios.c_cc, 'data.cc[index] || 0', 'i8') }}};
        }
        return 0;
      }
      case {{{ cDefs.TCSETS }}}:
      case {{{ cDefs.TCSETSW }}}:
      case {{{ cDefs.TCSETSF }}}: {
        const data = {
          iflag: {{{ makeGetValue('pointer', C_STRUCTS.termios.c_iflag, 'i32') }}},
          oflag: {{{ makeGetValue('pointer', C_STRUCTS.termios.c_oflag, 'i32') }}},
          cflag: {{{ makeGetValue('pointer', C_STRUCTS.termios.c_cflag, 'i32') }}},
          lflag: {{{ makeGetValue('pointer', C_STRUCTS.termios.c_lflag, 'i32') }}},
          cc: [],
        };
        for (let index = 0; index < {{{ cDefs.NCCS }}}; ++index) {
          data.cc.push({{{ makeGetValue('pointer + index', C_STRUCTS.termios.c_cc, 'u8') }}});
        }
        tty.ioctl('TCSETS', data);
        return 0;
      }
      case {{{ cDefs.TIOCGWINSZ }}}: {
        const size = tty.ioctl('TIOCGWINSZ');
        HEAPU16[pointer >>> 1] = size[1];
        HEAPU16[(pointer + 2) >>> 1] = size[0];
        HEAPU16[(pointer + 4) >>> 1] = HEAPU16[(pointer + 6) >>> 1] = 0;
        return 0;
      }
      case {{{ cDefs.TIOCSWINSZ }}}:
        // xterm-pty 0.10.1 only implements the getter; this is its native
        // [columns, rows] state, also updated by the master resize callback.
        tty.winsize = [HEAPU16[(pointer + 2) >>> 1], HEAPU16[pointer >>> 1]];
        _raise(28);
        return 0;
      case {{{ cDefs.FIONREAD }}}:
        HEAP32[pointer >>> 2] = tty.fromLdiscToUpperBuffer.length;
        return 0;
      case {{{ cDefs.TCFLSH }}}:
        if (pointer < 0 || pointer > 2) return -{{{ cDefs.EINVAL }}};
        if (pointer === 0 || pointer === 2) {
          tty.fromLdiscToUpperBuffer.length = 0;
          tty.ldisc.clearToUpper();
          StingTTY.eof = 0;
        }
        if (pointer === 1 || pointer === 2) {
          tty.fromUpperToLdiscBuffer.length = 0;
          tty.ldisc.clearToLower();
        }
        return 0;
      case {{{ cDefs.TIOCGPGRP }}}:
        HEAP32[pointer >>> 2] = 0;
        return 0;
      case {{{ cDefs.TIOCSPGRP }}}:
        return -{{{ cDefs.EINVAL }}};
      case {{{ cDefs.TCGETA }}}: {
        const data = tty.ioctl('TCGETS');
        HEAPU16[pointer >>> 1] = data.iflag;
        HEAPU16[(pointer + 2) >>> 1] = data.oflag;
        HEAPU16[(pointer + 4) >>> 1] = data.cflag;
        HEAPU16[(pointer + 6) >>> 1] = data.lflag;
        HEAPU8[pointer + 8] = 0;
        for (let index = 0; index < 8; ++index) HEAPU8[pointer + 9 + index] = data.cc[index] || 0;
        return 0;
      }
      case {{{ cDefs.TCSETA }}}:
      case {{{ cDefs.TCSETAW }}}:
      case {{{ cDefs.TCSETAF }}}: {
        const data = tty.ioctl('TCGETS');
        data.iflag = (data.iflag & 0xffff0000) | HEAPU16[pointer >>> 1];
        data.oflag = (data.oflag & 0xffff0000) | HEAPU16[(pointer + 2) >>> 1];
        data.cflag = (data.cflag & 0xffff0000) | HEAPU16[(pointer + 4) >>> 1];
        data.lflag = (data.lflag & 0xffff0000) | HEAPU16[(pointer + 6) >>> 1];
        for (let index = 0; index < 8; ++index) data.cc[index] = HEAPU8[pointer + 9 + index];
        tty.ioctl('TCSETS', data);
        return 0;
      }
      default: return -{{{ cDefs.ENOTTY }}};
    }
  },
  sting_socket_op__deps: ['$StingSockets', '$StingErrno'],
  sting_socket_op__proxy: 'sync',
  sting_socket_op: function(id, operation, pointer, length) {
    const sock = StingSockets.sockets.get(id);
    if (!sock) return -{{{ cDefs.EBADF }}};
    try {
      switch (operation) {
        case 0: {
          if (sock.readClosed) return 0;
          const message = sock.sock_ops.recvmsg(sock, length);
          if (!message) return 0;
          HEAPU8.set(message.buffer, pointer);
          return message.buffer.length;
        }
        case 1:
          if (sock.writeClosed) return -{{{ cDefs.EPIPE }}};
          return sock.sock_ops.sendmsg(sock, HEAPU8, pointer, length);
        case 2: return sock.sock_ops.poll(sock);
        case 3:
          try { return sock.sock_ops.close(sock); }
          finally { StingSockets.sockets.delete(id); StingPoll.schedule(); }
        default: return -sock.sock_ops.ioctl(sock, operation, pointer);
      }
    } catch (error) {
      if (error.name === 'ErrnoError') return -error.errno;
      throw error;
    }
  },
  $StingNetworkCallback__deps: ['$withStackSave', '$callUserCallback',
    '$stringToUTF8OnStack', '$StingSockets'],
  $StingNetworkCallback: function(event, userData, callback) {
    const previous = StingSockets.callbacks[event];
    if (previous?.stingNative) {
      {{{ runtimeKeepalivePop() }}}
    }
    if (!callback) { StingSockets.on(event, null); return; }
    const handler = function(data) {
      callUserCallback(function() {
        if (event === 'error') {
          withStackSave(function() {
            const message = stringToUTF8OnStack(data[2]);
            {{{ makeDynCall('viiii', 'callback') }}}(data[0], data[1], message, userData);
          });
        } else {
          {{{ makeDynCall('vii', 'callback') }}}(data, userData);
        }
      });
    };
    handler.stingNative = true;
    {{{ runtimeKeepalivePush() }}}
    StingSockets.on(event, handler);
  },
  emscripten_set_socket_error_callback__deps: ['$StingNetworkCallback'],
  emscripten_set_socket_error_callback__proxy: 'sync',
  emscripten_set_socket_error_callback: function(userData, callback) { StingNetworkCallback('error', userData, callback); },
  emscripten_set_socket_open_callback__deps: ['$StingNetworkCallback'],
  emscripten_set_socket_open_callback__proxy: 'sync',
  emscripten_set_socket_open_callback: function(userData, callback) { StingNetworkCallback('open', userData, callback); },
  emscripten_set_socket_listen_callback__deps: ['$StingNetworkCallback'],
  emscripten_set_socket_listen_callback__proxy: 'sync',
  emscripten_set_socket_listen_callback: function(userData, callback) { StingNetworkCallback('listen', userData, callback); },
  emscripten_set_socket_connection_callback__deps: ['$StingNetworkCallback'],
  emscripten_set_socket_connection_callback__proxy: 'sync',
  emscripten_set_socket_connection_callback: function(userData, callback) { StingNetworkCallback('connection', userData, callback); },
  emscripten_set_socket_message_callback__deps: ['$StingNetworkCallback'],
  emscripten_set_socket_message_callback__proxy: 'sync',
  emscripten_set_socket_message_callback: function(userData, callback) { StingNetworkCallback('message', userData, callback); },
  emscripten_set_socket_close_callback__deps: ['$StingNetworkCallback'],
  emscripten_set_socket_close_callback__proxy: 'sync',
  emscripten_set_socket_close_callback: function(userData, callback) { StingNetworkCallback('close', userData, callback); },
};
// Socket syscalls execute on the browser thread, while file bytes stay in
// shared native memory. Errors cross the libc ABI as negative errno values.
for (const key of Object.keys(StingWasmLibrary)) {
  if (!key.startsWith('__syscall_') || typeof StingWasmLibrary[key] !== 'function') continue;
  const original = StingWasmLibrary[key];
  StingWasmLibrary[key] = new Function('return function ' + key + '(' +
    original.toString().match(/^[^(]*\(([^)]*)\)/)[1] + ') { try { return (' +
    original.toString() + ').apply(null, arguments); } catch (error) {' +
    "if (error.name === 'ErrnoError') return -error.errno; throw error; } };" )();
  StingWasmLibrary[key + '__proxy'] = 'sync';
  (StingWasmLibrary[key + '__deps'] ||= []).push('$StingErrno');
}
addToLibrary(StingWasmLibrary);
