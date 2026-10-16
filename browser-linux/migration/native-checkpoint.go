// Replaces the pinned converter's get-qemu-state command. Native preboot is
// deliberately isolated from the hot artifacts, runtime info and user disk.
package main

import (
	"bufio"
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"time"
)

const checkpointMarker = "STING_PREBOOT_CHECKPOINT_V1"

func digestFile(path string) (string, error) {
	file, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer file.Close()
	hash := sha256.New()
	_, err = io.Copy(hash, file)
	if err != nil {
		return "", err
	}
	return hex.EncodeToString(hash.Sum(nil)), nil
}

func emptyShare(path string) error {
	return filepath.WalkDir(path, func(name string, entry os.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if !entry.IsDir() {
			return fmt.Errorf("native preboot share is not empty: %s", name)
		}
		return nil
	})
}

func zeroDisk(path string) (int64, error) {
	file, err := os.Open(path)
	if err != nil {
		return 0, err
	}
	defer file.Close()
	stat, err := file.Stat()
	if err != nil {
		return 0, err
	}
	if !stat.Mode().IsRegular() || stat.Size() < 2048 {
		return 0, fmt.Errorf("invalid native blank device")
	}
	var buffer [65536]byte
	for {
		n, err := file.Read(buffer[:])
		for _, value := range buffer[:n] {
			if value != 0 {
				return 0, fmt.Errorf("native preboot disk must be unformatted and all-zero")
			}
		}
		if err == io.EOF {
			return stat.Size(), nil
		}
		if err != nil {
			return 0, err
		}
	}
}

type qmpClient struct {
	decoder  *json.Decoder
	encoder  *json.Encoder
	sequence int
}

func (q *qmpClient) call(command string, arguments any, result any) error {
	q.sequence++
	id := q.sequence
	encodeErr := q.encoder.Encode(map[string]any{"execute": command, "arguments": arguments, "id": id})
	if encodeErr != nil {
		return encodeErr
	}
	for {
		var response struct {
			ID     int             `json:"id"`
			Return json.RawMessage `json:"return"`
			Error  json.RawMessage `json:"error"`
		}
		decodeErr := q.decoder.Decode(&response)
		if decodeErr != nil {
			return decodeErr
		}
		if response.ID != id {
			continue
		}
		if len(response.Error) != 0 {
			return fmt.Errorf("QMP %s: %s", command, response.Error)
		}
		if result != nil {
			return json.Unmarshal(response.Return, result)
		}
		return nil
	}
}

func capture() error {
	output := flag.String("output", "/pack/vm.state", "completed migration output")
	argsFile := flag.String("args-json", "", "exact native QEMU argument JSON")
	provenance := flag.String("provenance", "/pack/preboot.json", "checkpoint provenance JSON")
	flag.Parse()
	if *argsFile == "" || flag.NArg() != 1 {
		return fmt.Errorf("require --args-json and exact native QEMU executable")
	}
	argsData, err := os.ReadFile(*argsFile)
	if err != nil {
		return err
	}
	var args []string
	err = json.Unmarshal(argsData, &args)
	if err != nil {
		return err
	}
	var diskBytes int64
	shares := 0
	for index := range args {
		switch args[index] {
		case "-incoming":
			return fmt.Errorf("native checkpoint source cannot itself restore RAM")
		case "-virtfs":
			if index+1 >= len(args) {
				return fmt.Errorf("missing native share options")
			}
			found := false
			for _, field := range strings.Split(args[index+1], ",") {
				path, ok := strings.CutPrefix(field, "path=")
				if ok {
					shareErr := emptyShare(path)
					if shareErr != nil {
						return shareErr
					}
					found = true
				}
			}
			if !found {
				return fmt.Errorf("native 9p export has no isolated path")
			}
			shares++
		case "-drive":
			if index+1 >= len(args) {
				return fmt.Errorf("missing native drive options")
			}
			if strings.Contains(args[index+1], "file=/disk.img,") || strings.HasSuffix(args[index+1], "file=/disk.img") {
				diskBytes, err = zeroDisk("/disk.img")
				if err != nil {
					return err
				}
			}
		case "-netdev":
			if index+1 >= len(args) || !strings.HasPrefix(args[index+1], "socket,id=vmnic,connect=") {
				return fmt.Errorf("unexpected native network backend")
			}
			// The guest has not brought up a link. No host relay or external
			// network is ever connected to the reusable checkpoint source.
			args[index+1] = "socket,id=vmnic,listen=127.0.0.1:0"
		}
	}
	if diskBytes == 0 || shares != 3 {
		return fmt.Errorf("native preboot requires zero disk and three empty isolated exports")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 120*time.Second)
	defer cancel()
	directory, err := os.MkdirTemp("", "sting-preboot-")
	if err != nil {
		return err
	}
	defer os.RemoveAll(directory)
	socket := filepath.Join(directory, "qmp.sock")
	listener, err := net.Listen("unix", socket)
	if err != nil {
		return err
	}
	defer listener.Close()
	unix, unixOK := listener.(*net.UnixListener)
	if unixOK {
		_ = unix.SetDeadline(time.Now().Add(120 * time.Second))
	}
	args = append(args, "-monitor", "none", "-qmp", "unix:"+socket)
	command := exec.CommandContext(ctx, flag.Arg(0), args...)
	command.Stderr = os.Stderr
	// Keeping an unwritten pipe open makes the guest's explicit release gate
	// block without EOF. Nothing in this program can release that gate.
	stdin, err := command.StdinPipe()
	if err != nil {
		return err
	}
	defer stdin.Close()
	stdout, err := command.StdoutPipe()
	if err != nil {
		return err
	}
	err = command.Start()
	if err != nil {
		return err
	}
	defer func() { _ = command.Process.Kill(); _ = command.Wait() }()
	connection, err := listener.Accept()
	if err != nil {
		return err
	}
	defer connection.Close()
	_ = connection.SetDeadline(time.Now().Add(120 * time.Second))
	qmp := qmpClient{decoder: json.NewDecoder(connection), encoder: json.NewEncoder(connection)}
	var greeting map[string]any
	err = qmp.decoder.Decode(&greeting)
	if err != nil {
		return err
	}
	if greeting["QMP"] == nil {
		return fmt.Errorf("missing QMP greeting")
	}
	err = qmp.call("qmp_capabilities", map[string]any{}, nil)
	if err != nil {
		return err
	}
	gate := make(chan error, 1)
	go func() {
		scanner := bufio.NewScanner(stdout)
		seen := false
		for scanner.Scan() {
			line := scanner.Text()
			fmt.Fprintln(os.Stdout, line)
			if !seen && strings.TrimSpace(line) == checkpointMarker {
				seen = true
				gate <- nil
			}
		}
		if !seen {
			scanErr := scanner.Err()
			if scanErr != nil {
				gate <- scanErr
			} else {
				gate <- fmt.Errorf("QEMU exited before the safe checkpoint gate")
			}
		}
	}()
	select {
	case err := <-gate:
		if err != nil {
			return err
		}
	case <-ctx.Done():
		return ctx.Err()
	}
	err = qmp.call("stop", map[string]any{}, nil)
	if err != nil {
		return err
	}
	var status struct {
		Status string `json:"status"`
	}
	err = qmp.call("query-status", map[string]any{}, &status)
	if err != nil {
		return err
	}
	if status.Status != "paused" {
		return fmt.Errorf("checkpoint source is not paused: %s", status.Status)
	}
	_, statErr := os.Stat(*output)
	if !os.IsNotExist(statErr) {
		return fmt.Errorf("checkpoint output must not exist: %s", *output)
	}
	// Preserve a live destination carrier, not the disconnected native
	// listener's link-down bit. The guest is paused before DHCP and the
	// listener remains unconnected; no native network session is captured.
	err = qmp.call("set_link", map[string]any{"name": "vmnic", "up": true}, nil)
	if err != nil {
		return err
	}
	// Migration preserves a paused source runstate. Let the CPUs run while the
	// unwritten serial pipe still holds the immutable gate, so the destination
	// autostarts instead of requiring an unavailable monitor-side "cont".
	err = qmp.call("cont", map[string]any{}, nil)
	if err != nil {
		return err
	}
	err = qmp.call("query-status", map[string]any{}, &status)
	if err != nil {
		return err
	}
	if status.Status != "running" {
		return fmt.Errorf("checkpoint gate did not resume: %s", status.Status)
	}
	err = qmp.call("migrate", map[string]any{"uri": "file:" + *output}, nil)
	if err != nil {
		return err
	}
	for {
		var migration struct {
			Status string `json:"status"`
			Error  string `json:"error-desc"`
		}
		err = qmp.call("query-migrate", map[string]any{}, &migration)
		if err != nil {
			return err
		}
		if migration.Status == "completed" {
			break
		}
		if migration.Status == "failed" || migration.Status == "cancelled" {
			return fmt.Errorf("migration %s: %s", migration.Status, migration.Error)
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(20 * time.Millisecond):
		}
	}
	state, err := os.OpenFile(*output, os.O_RDWR, 0)
	if err != nil {
		return err
	}
	err = state.Sync()
	if err != nil {
		state.Close()
		return err
	}
	header := make([]byte, 4)
	_, err = state.ReadAt(header, 0)
	stat, statErr := state.Stat()
	state.Close()
	if err != nil || statErr != nil || !bytes.Equal(header, []byte{'Q', 'E', 'V', 'M'}) || stat.Size() <= 8 {
		return fmt.Errorf("invalid completed QEMU migration stream")
	}
	hashes := map[string]string{}
	for name, path := range map[string]string{"state": *output, "nativeQemu": flag.Arg(0), "kernel": "/pack/bzImage", "bootstrap": "/pack/rootfs.bin"} {
		digest, err := digestFile(path)
		if err != nil {
			return err
		}
		hashes[name] = digest
	}
	metadata := map[string]any{
		"schema": 1, "kind": "immutable-native-preboot-not-user-persistence", "gate": checkpointMarker,
		"qemuCommit": "8604ed49a3cde392890b014a8d5a959c8a2fe72a", "converterCommit": "ecb4caa499f19f1d5cfcddd43b80aa78f98e5102",
		"createdAt": time.Now().UTC().Format(time.RFC3339Nano), "migrationStatus": "completed", "stateBytes": stat.Size(),
		"sourceRunstate": status.Status, "sourceGateReleased": false,
		"nativeArgs": args, "hashes": hashes, "persistenceDeviceBytes": diskBytes,
		"capturedRuntimeBindings": false, "capturedMutableDisk": false, "nativePersistenceSource": "verified-all-zero-unformatted",
	}
	encoded, err := json.MarshalIndent(metadata, "", "  ")
	if err != nil {
		return err
	}
	err = os.WriteFile(*provenance, append(encoded, '\n'), 0644)
	if err != nil {
		return err
	}
	return qmp.call("quit", map[string]any{}, nil)
}

func main() {
	err := capture()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
