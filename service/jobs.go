package main

import (
	"context"
	"encoding/json"
	"errors"
	"sync"
	"time"
)

// Work that takes a while (copies, transfers, deletes): it runs on its own,
// the app follows it through events, and it can be stopped.
type Jobs struct {
	mu      sync.Mutex
	running map[string]*Job
	events  *Events
	device  string
}

type Job struct {
	ID     string
	Type   string
	jobs   *Jobs
	cancel context.CancelFunc
	// What the app shows of it (name, items, drive, direction, moving).
	metadata map[string]any

	mu           sync.Mutex
	lastSent     time.Time
	started      time.Time
	bytesDone    int64
	bytesTotal   int64
	itemsDone    int
	itemsTotal   int
	lastProgress float64
}

// Job progress events at most this often.
const progressEvery = 150 * time.Millisecond

var errStopped = errors.New("stopped")

func newJobs(events *Events, device string) *Jobs {
	return &Jobs{running: map[string]*Job{}, events: events, device: device}
}

// Start `run` as a job of `kind`; its id at once.
func (j *Jobs) start(kind string, metadata map[string]any, run func(ctx context.Context, job *Job) (any, error)) string {
	ctx, cancel := context.WithCancel(context.Background())
	job := &Job{ID: newUUID(), Type: kind, jobs: j, cancel: cancel, metadata: metadata, started: time.Now()}
	j.mu.Lock()
	j.running[job.ID] = job
	j.mu.Unlock()
	base := func() map[string]any {
		return map[string]any{"job_id": job.ID, "job_type": kind, "device_id": j.device}
	}
	j.events.emit("JobQueued", base())
	j.events.emit("JobStarted", base())
	go func() {
		defer cancel()
		output, err := run(ctx, job)
		j.mu.Lock()
		delete(j.running, job.ID)
		j.mu.Unlock()
		switch {
		case ctx.Err() != nil || errors.Is(err, errStopped):
			j.events.emit("JobCancelled", base())
		case err != nil:
			payload := base()
			payload["error"] = err.Error()
			if _, ok := err.(failure); !ok {
				logf(warn, "%s failed: %v", kind, err)
			}
			j.events.emit("JobFailed", payload)
		default:
			payload := base()
			if output == nil {
				output = map[string]any{}
			}
			payload["output"] = output
			j.events.emit("JobCompleted", payload)
		}
	}()
	return job.ID
}

func (j *Jobs) cancel(id string) bool {
	j.mu.Lock()
	job := j.running[id]
	j.mu.Unlock()
	if job == nil {
		return false
	}
	job.cancel()
	return true
}

// What is done of the job: items and bytes, out of how many.
func (job *Job) progress(itemsDone, itemsTotal int, bytesDone, bytesTotal int64, force bool) {
	job.mu.Lock()
	job.itemsDone, job.itemsTotal, job.bytesDone, job.bytesTotal = itemsDone, itemsTotal, bytesDone, bytesTotal
	now := time.Now()
	if !force && now.Sub(job.lastSent) < progressEvery {
		job.mu.Unlock()
		return
	}
	job.lastSent = now
	fraction := 0.0
	switch {
	case bytesTotal > 0:
		fraction = float64(bytesDone) / float64(bytesTotal)
	case itemsTotal > 0:
		fraction = float64(itemsDone) / float64(itemsTotal)
	}
	if fraction > 1 {
		fraction = 1
	}
	rate := 0.0
	if elapsed := now.Sub(job.started).Seconds(); elapsed > 0.5 {
		rate = float64(bytesDone) / elapsed
	}
	job.lastProgress = fraction
	job.mu.Unlock()
	job.jobs.events.emit("JobProgress", map[string]any{
		"job_id":    job.ID,
		"job_type":  job.Type,
		"device_id": job.jobs.device,
		"progress":  fraction,
		"message":   nil,
		"generic_progress": map[string]any{
			"percentage": fraction,
			"phase":      job.Type,
			"message":    "",
			"completion": map[string]any{
				"completed":       itemsDone,
				"total":           itemsTotal,
				"bytes_completed": bytesDone,
				"total_bytes":     bytesTotal,
			},
			"performance": map[string]any{"rate": rate},
			"metadata":    job.metadata,
		},
	})
}

// Run `run` as a job and wait for it: its output, or why it failed.
func (j *Jobs) runAndWait(kind string, metadata map[string]any, run func(ctx context.Context, job *Job) (any, error)) (string, any, error) {
	type result struct {
		output any
		err    error
	}
	finished := make(chan result, 1)
	id := j.start(kind, metadata, func(ctx context.Context, job *Job) (any, error) {
		output, err := run(ctx, job)
		if ctx.Err() != nil && err == nil {
			err = errStopped
		}
		finished <- result{output, err}
		return output, err
	})
	r := <-finished
	if errors.Is(r.err, errStopped) {
		return id, nil, fail("Stopped")
	}
	return id, r.output, r.err
}

// A job's answer to the action that started it.
func receipt(id, kind string) map[string]any { return map[string]any{"id": id, "job_name": kind} }

func init() {
	register("jobs.cancel", func(s *Service, input json.RawMessage) (any, error) {
		var in struct {
			JobID string `json:"job_id"`
		}
		if err := decode(input, &in); err != nil {
			return nil, err
		}
		if !s.jobs.cancel(in.JobID) {
			return nil, fail("Job %s not found", in.JobID)
		}
		return map[string]any{"job_id": in.JobID}, nil
	})
}
