package main

import (
	"encoding/json"
	"fmt"
	"net/http"
	"time"
)

type TimeData struct {
	Seconds int `json:"seconds"`
}

func saveHandler(w http.ResponseWriter, r *http.Request) {
	var data TimeData

	err := json.NewDecoder(r.Body).Decode(&data)
	if err != nil {
		fmt.Printf("Decoding error: %v\n", err)
		http.Error(w, "Invalid JSON", http.StatusBadRequest)
		return
	}

	fmt.Printf("Received Value: %d seconds\n", data.Seconds)

	w.WriteHeader(http.StatusOK)
	fmt.Fprintln(w, "Success!")
}

func healthHandler(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(map[string]string{
		"status": "success",
		"time":   time.Now().Format(time.RFC3339),
	})
}
