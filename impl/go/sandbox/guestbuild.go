// Guest build protocol between the Darwin backend (build_darwin.go) and the
// in-guest build helper (guestbuild_linux.go). Darwin has no overlayfs and
// cannot exec Linux scripts, so the env build (spec/env.md section 3.6) runs
// inside the VZ guest: the host creates a dedicated sandbox and starts one
// long-lived exec of the broker binary re-executed as
//
//	/sbin/sting-vmbroker __sandbox-guestbuild
//
// which serves requests for the build's whole life. The helper runs with no
// capabilities (every sandboxed process does), so it first enters a user
// namespace of its own — that restores a full capability set over a private
// mount namespace where it mounts a tmpfs and the build overlay. The layers
// must live on that tmpfs: an overlayfs mounted in a user namespace accepts
// only lowers/upper/work on superblocks owned by the same namespace, which
// the sandbox's workspace overlay and tmpfs are not.
//
// Messages are framed as one little-endian u32 length followed by a payload
// starting with an op byte; the payload continues with uvarint numbers and
// length-prefixed strings/blobs, the shared codec of encdec.go.
//
//	host -> helper
//	  gbOpLowers   ordered farm names, new farm (name, tar) pairs, upper tar
//	  gbOpRun      script blob, argv, env, timeout ns
//	  gbOpUnmount  (reply carries the upper tar)
//	  gbOpQuit
//	helper -> host
//	  gbReady      setup done
//	  gbOK         request succeeded
//	  gbErr        message
//	  gbLog        script output chunk
//	  gbResult     exit, signal, timed out (0/1)
//	  gbPull       upper tar (unmount reply)
package sandbox

import "encoding/binary"

// guestBuildArg is argv[1] of the in-guest build helper; init() turns any
// binary linking this package into the helper when it sees it (the guest
// invokes the broker binary itself).
const guestBuildArg = "__sandbox-guestbuild"

const (
	gbOpLowers  = 'L'
	gbOpRun     = 'R'
	gbOpUnmount = 'U'
	gbOpQuit    = 'Q'

	gbReady  = 'Y'
	gbOK     = 'K'
	gbErr    = 'E'
	gbLog    = 'O'
	gbResult = 'X'
	gbPull   = 'P'
)

// gbMaxFrame bounds one protocol message: a farm or upper tar rides a
// single frame, so the bound is a memory guard, not a size limit on trees.
const gbMaxFrame = 1 << 30

// Xattr markers bridging the upper between a Linux overlay in the guest
// and a host directory that cannot recreate device nodes. A whiteout is a
// zero-sized regular file carrying whiteoutXattrName; another device node
// is a zero-sized regular file carrying devnodeXattrName as
// "c|b:major:minor". The guest's userxattr overlay still makes real
// whiteout character devices and user.overlay.opaque xattrs, which tar
// transports: on extract each side materializes the other's encoding.
const (
	whiteoutXattrName = "user.overlay.whiteout"
	devnodeXattrName  = "user.sting.devnode"
	opaqueXattrTar    = "user.overlay.opaque"
)

// gbFrame wraps one payload in its length prefix.
func gbFrame(payload []byte) []byte {
	out := make([]byte, 4, 4+len(payload))
	binary.LittleEndian.PutUint32(out, uint32(len(payload)))
	return append(out, payload...)
}

// gbFrameLen returns the payload length a complete frame prefix describes,
// or -1 while the prefix is incomplete.
func gbFrameLen(buf []byte) int64 {
	if len(buf) < 4 {
		return -1
	}
	return int64(binary.LittleEndian.Uint32(buf))
}
