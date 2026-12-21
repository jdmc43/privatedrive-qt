package main

import (
	"encoding/json"
	"sync"
)

// Events for the app's subscription: jobs, and files changing in a folder
// it opened. Each subscriber has a queue; one that falls this far behind
// misses events rather than holding anything up.
const eventQueue = 1024

type Events struct {
	mu   sync.Mutex
	next int
	subs map[int]chan []byte
}

func newEvents() *Events { return &Events{subs: map[int]chan []byte{}} }

func (e *Events) subscribe() (int, <-chan []byte) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.next++
	queue := make(chan []byte, eventQueue)
	e.subs[e.next] = queue
	return e.next, queue
}

func (e *Events) unsubscribe(id int) {
	e.mu.Lock()
	defer e.mu.Unlock()
	delete(e.subs, id)
}

// Send `{"Event": {kind: payload}}` to every subscriber.
func (e *Events) emit(kind string, payload any) {
	data, err := json.Marshal(map[string]any{"Event": map[string]any{kind: payload}})
	if err != nil {
		return
	}
	data = append(data, '\n')
	e.mu.Lock()
	defer e.mu.Unlock()
	for _, queue := range e.subs {
		select {
		case queue <- data:
		default:
		}
	}
}
