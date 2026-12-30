package main

import (
	"errors"
	"flag"
	"fmt"
	"io"
	"os"

	"github.com/R0smontis/farlink/server/internal/auth"
	"github.com/R0smontis/farlink/server/internal/store"
)

// Local administration only. Never create a user session, dispatch a command
// or print a router credential. Check runs the same candidate query as the API.
func runRouterWake(args []string, out io.Writer) error {
	if len(args) == 0 || (args[0] != "approve" && args[0] != "check" && args[0] != "revoke") {
		return errors.New("expected router-wake approve, check or revoke")
	}
	flags := flag.NewFlagSet("router-wake", flag.ContinueOnError)
	db := flags.String("db", "", "Existing Farlink database")
	account := flags.String("account", "", "Account that owns the device")
	mac := flags.String("mac", "", "Device Ethernet MAC")
	request := flags.String("request", "", "Pending request ID shown in LuCI")
	if err := flags.Parse(args[1:]); err != nil {
		return err
	}
	address := store.RouterMAC(*mac)
	if flags.NArg() != 0 || *db == "" || store.NormalizeUsername(*account) == "" || address == "" || !auth.IsLowerHex(*request, 16) {
		return errors.New("expected --db PATH --account NAME --mac ADDRESS --request ID")
	}
	if info, err := os.Stat(*db); err != nil || !info.Mode().IsRegular() {
		return errors.New("expected an existing database file")
	}
	st, err := store.Open(*db)
	if err != nil {
		return err
	}
	defer st.Close()
	userID, deviceID, err := st.ResolveWakeTarget(*account, address, *request)
	if errors.Is(err, store.ErrNotFound) {
		return errors.New("expected one verified device matching this account, MAC and router request")
	}
	if err != nil {
		return err
	}
	if args[0] != "check" {
		if err = st.SetWakeApproval(userID, deviceID, address, *request, args[0] == "approve"); err != nil {
			return err
		}
	}
	routes, err := st.WakeCandidatesForDevice(userID, "", address, deviceID)
	if err != nil {
		return err
	}
	active := false
	for _, route := range routes {
		if route.AssignmentID == *request {
			active = true
			break
		}
	}
	fmt.Fprintf(out, "authorized=%t packets_sent=0\n", active)
	if active != (args[0] != "revoke") {
		return errors.New("wake authorization does not match the requested state")
	}
	return nil
}
