package main

import (
	"log"
	"net/http"
	"os"
	"time"

	"krisyotam/spages/internal/server"
)

func main() {
	addr := getenv("SPAGES_ADDR", "127.0.0.1:3090")
	s, err := server.New(server.Config{Token: os.Getenv("SPAGES_TOKEN"), BaseURL: getenv("SPAGES_BASE_URL", "http://"+addr), DataDir: getenv("SPAGES_DATA", "./data")})
	if err != nil {
		log.Fatal(err)
	}
	httpServer := &http.Server{
		Addr:              addr,
		Handler:           s.Handler(),
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       10 * time.Second,
		WriteTimeout:      15 * time.Second,
		IdleTimeout:       60 * time.Second,
	}
	log.Printf("spages listening on %s", addr)
	log.Fatal(httpServer.ListenAndServe())
}

func getenv(k, def string) string {
	if v := os.Getenv(k); v != "" {
		return v
	}
	return def
}
