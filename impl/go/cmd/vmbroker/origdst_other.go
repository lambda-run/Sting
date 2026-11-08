//go:build !linux

package main

import "net"

// origDstPort reports 0 off Linux — iptables REDIRECT does not exist there.
func origDstPort(c net.Conn) (uint16, error) { return 0, nil }
