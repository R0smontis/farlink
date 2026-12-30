package main

import (
	"context"
	"crypto/tls"
	"errors"
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"
	"os/signal"
	"syscall"
	"time"

	"github.com/R0smontis/farlink/server/internal/api"
	"github.com/R0smontis/farlink/server/internal/config"
	sig "github.com/R0smontis/farlink/server/internal/signal"
	"github.com/R0smontis/farlink/server/internal/store"
)

func main() {
	if len(os.Args) < 2 {
		usage()
		os.Exit(2)
	}
	switch os.Args[1] {
	case "serve":
		runServe(os.Args[2:])
	case "user":
		runUser(os.Args[2:])
	case "invite":
		runInvite(os.Args[2:])
	case "router-wake":
		if err := runRouterWake(os.Args[2:], os.Stdout); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
	case "bind-link":
		if err := runBindLink(os.Args[2:], os.Stdout); err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(2)
		}
	case "version":
		fmt.Println(config.ServerVersion)
	default:
		usage()
		os.Exit(2)
	}
}

func usage() {
	fmt.Fprintln(os.Stderr, `farlink-server - lightweight Farlink signaling & account sync server

Commands:
  serve   [--config config.json] [--listen :9099] [--db farlink-server.db] [--cert cert.pem --key key.pem]
  user    add|list|disable|enable|reset-password [--db farlink-server.db] ...
  invite  create|list [--db farlink-server.db] ...
  router-wake approve|check|revoke --db PATH --account NAME --mac ADDRESS --request ID
  bind-link --endpoint wss://signal.example.com:9099[/path]   (print client settings; offline)
  version`)
}

func runServe(args []string) {
	fs := flag.NewFlagSet("serve", flag.ExitOnError)
	cfgPath := fs.String("config", "", "Path to JSON config file")
	listen := fs.String("listen", "", "Listen address (default :9099)")
	dbPath := fs.String("db", "", "SQLite database path")
	certFile := fs.String("cert", "", "TLS certificate PEM path")
	keyFile := fs.String("key", "", "TLS private key PEM path")
	allowInsecure := fs.Bool("allow-insecure", false, "Allow plain HTTP/WS without TLS (local/proxy only)")
	_ = fs.Parse(args)

	cfg := config.Default()
	if *cfgPath != "" {
		loaded, err := config.LoadFile(*cfgPath)
		if err != nil {
			log.Fatalf("load config: %v", err)
		}
		cfg = loaded
	}
	if *listen != "" {
		cfg.ListenAddr = *listen
	}
	if *dbPath != "" {
		cfg.DBPath = *dbPath
	}
	if *certFile != "" {
		cfg.TLSCertFile = *certFile
	}
	if *keyFile != "" {
		cfg.TLSKeyFile = *keyFile
	}
	if *allowInsecure {
		cfg.AllowInsecure = true
	}
	cfg.ApplyDefaults()

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		log.Fatalf("open store: %v", err)
	}
	defer st.Close()

	hub := sig.NewHub(cfg, st)
	srv := api.NewServer(cfg, st, hub)

	httpServer := &http.Server{
		Addr:              cfg.ListenAddr,
		Handler:           srv.Handler(),
		ReadHeaderTimeout: 10 * time.Second,
		IdleTimeout:       120 * time.Second,
	}

	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()
	go hub.RefreshIPv6STUN(ctx)

	go func() {
		<-ctx.Done()
		shutdownCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()
		_ = httpServer.Shutdown(shutdownCtx)
	}()

	if cfg.TLSCertFile != "" && cfg.TLSKeyFile != "" {
		httpServer.TLSConfig = &tls.Config{
			MinVersion: tls.VersionTLS12,
		}
		log.Printf("%s listening on https/wss://%s (db=%s)", config.ServerVersion, cfg.ListenAddr, cfg.DBPath)
		if err := httpServer.ListenAndServeTLS(cfg.TLSCertFile, cfg.TLSKeyFile); err != nil && !errors.Is(err, http.ErrServerClosed) {
			log.Fatalf("serve tls: %v", err)
		}
		return
	}
	if !cfg.AllowInsecure {
		log.Fatal("TLS cert/key required (pass --cert and --key, or --allow-insecure behind a TLS proxy)")
	}
	log.Printf("%s listening on http/ws://%s (insecure mode, db=%s)", config.ServerVersion, cfg.ListenAddr, cfg.DBPath)
	if err := httpServer.ListenAndServe(); err != nil && !errors.Is(err, http.ErrServerClosed) {
		log.Fatalf("serve: %v", err)
	}
}

func runUser(args []string) {
	if len(args) < 1 {
		log.Fatal("usage: farlink-server user add|list|disable|enable|reset-password ...")
	}
	sub := args[0]
	fs := flag.NewFlagSet("user "+sub, flag.ExitOnError)
	dbPath := fs.String("db", "farlink-server.db", "SQLite database path")
	username := fs.String("username", "", "Account username")
	password := fs.String("password", "", "Account password")
	isAdmin := fs.Bool("admin", false, "Grant admin role")
	_ = fs.Parse(args[1:])

	st, err := store.Open(*dbPath)
	if err != nil {
		log.Fatalf("open store: %v", err)
	}
	defer st.Close()

	switch sub {
	case "add":
		u, err := st.CreateUser(*username, *password, *isAdmin, time.Now())
		if err != nil {
			log.Fatalf("create user: %v", err)
		}
		fmt.Printf("created user id=%d username=%s admin=%v\n", u.ID, u.Username, u.IsAdmin)
	case "list":
		users, err := st.ListUsers()
		if err != nil {
			log.Fatalf("list users: %v", err)
		}
		for _, u := range users {
			fmt.Printf("id=%d username=%s admin=%v disabled=%v totp=%v\n",
				u.ID, u.Username, u.IsAdmin, u.Disabled, u.TOTPEnabled)
		}
	case "disable":
		if err := st.SetUserDisabled(*username, true, time.Now()); err != nil {
			log.Fatalf("disable user: %v", err)
		}
		fmt.Printf("disabled user %s\n", *username)
	case "enable":
		if err := st.SetUserDisabled(*username, false, time.Now()); err != nil {
			log.Fatalf("enable user: %v", err)
		}
		fmt.Printf("enabled user %s\n", *username)
	case "reset-password":
		if err := st.ResetUserPassword(*username, *password, time.Now()); err != nil {
			log.Fatalf("reset password: %v", err)
		}
		fmt.Printf("updated password for %s\n", *username)
	default:
		log.Fatalf("unknown user subcommand %q", sub)
	}
}

func runInvite(args []string) {
	if len(args) < 1 {
		log.Fatal("usage: farlink-server invite create|list ...")
	}
	sub := args[0]
	fs := flag.NewFlagSet("invite "+sub, flag.ExitOnError)
	dbPath := fs.String("db", "farlink-server.db", "SQLite database path")
	uses := fs.Int("uses", 1, "Maximum registrations allowed")
	ttl := fs.Duration("expires", 24*time.Hour, "Invite lifetime (e.g. 24h, 168h)")
	createdBy := fs.String("by", "admin", "Creator label")
	_ = fs.Parse(args[1:])

	st, err := store.Open(*dbPath)
	if err != nil {
		log.Fatalf("open store: %v", err)
	}
	defer st.Close()

	switch sub {
	case "create":
		raw, inv, err := st.CreateInvite(*createdBy, *uses, *ttl, time.Now())
		if err != nil {
			log.Fatalf("create invite: %v", err)
		}
		fmt.Printf("invite_code=%s max_uses=%d expires_at=%s\n", raw, inv.MaxUses, time.Unix(inv.ExpiresAt, 0).UTC().Format(time.RFC3339))
	case "list":
		invites, err := st.ListInvites()
		if err != nil {
			log.Fatalf("list invites: %v", err)
		}
		for _, inv := range invites {
			fmt.Printf("prefix=%s used=%d/%d expires_at=%s by=%s\n",
				inv.CodePrefix, inv.UsedCount, inv.MaxUses, time.Unix(inv.ExpiresAt, 0).UTC().Format(time.RFC3339), inv.CreatedBy)
		}
	default:
		log.Fatalf("unknown invite subcommand %q", sub)
	}
}
