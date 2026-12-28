package main

import (
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
	"unicode/utf8"
)

const maxTermScrollbackBytes = 65536

type TermQuickAction struct {
	Label   string `json:"label"`
	Send    string `json:"send"`
	Primary bool   `json:"primary,omitempty"`
}

type TermSessionInfo struct {
	ID      string            `json:"id"`
	Title   string            `json:"title"`
	Shell   string            `json:"shell"`
	Status  string            `json:"status"` // "running" | "waiting_approval" | "idle" | "exited"
	Snippet string            `json:"snippet,omitempty"`
	Actions []TermQuickAction `json:"actions,omitempty"`
}

type termSession struct {
	id         string
	title      string
	shell      string
	cwd        string
	cmd        *exec.Cmd
	stdin      io.WriteCloser
	mu         sync.Mutex
	scrollback []byte
	status     string
	snippet    string
	actions    []TermQuickAction
	cmdStartAt time.Time
	triageSeq  uint64
	alive      atomic.Bool
}

func (ts *termSession) snapshotInfoLocked() TermSessionInfo {
	acts := make([]TermQuickAction, len(ts.actions))
	copy(acts, ts.actions)
	return TermSessionInfo{
		ID:      ts.id,
		Title:   ts.title,
		Shell:   ts.shell,
		Status:  ts.status,
		Snippet: ts.snippet,
		Actions: acts,
	}
}

type TermManager struct {
	exeDir    string
	defaultWD string
	mu        sync.RWMutex
	sessions  map[string]*termSession
	order     []string
	nextNum   int
	onOutput  func(sessionID string, chunk string)
	onState   func(info TermSessionInfo, alertReason string)
}

func NewTermManager(exeDir string, onOutput func(string, string), onState func(TermSessionInfo, string)) *TermManager {
	wd := filepath.Clean(filepath.Join(exeDir, "..", "..", ".."))
	if st, err := os.Stat(wd); err != nil || !st.IsDir() {
		if home, err2 := os.UserHomeDir(); err2 == nil {
			wd = home
		} else {
			wd = exeDir
		}
	}
	return &TermManager{
		exeDir:    exeDir,
		defaultWD: wd,
		sessions:  make(map[string]*termSession),
		onOutput:  onOutput,
		onState:   onState,
	}
}

var ansiStripRe = regexp.MustCompile(`\x1b\[[0-9;?]*[a-zA-Z]|\x1b\][^\x07\x1b]*(\x07|\x1b\\)|\x1b[()][AB012]`)

var (
	ynPromptRe     = regexp.MustCompile(`(?i)(\(y/n\)|\[y/n\]|\(yes/no\)|allow\s|approve|proceed\?|continue\?|do you want to|是否继续|确认.*\?)`)
	choicePromptRe = regexp.MustCompile(`(?i)(^\s*[❯>]\s*\d+[\.\)]|\[\d/\d\]|select an option|choose an option|请输入选项)`)
	pagerPromptRe  = regexp.MustCompile(`(?i)(--\s*more\s*--|press enter to continue|按任意键继续|\(end\)\s*$)`)
	shellIdleRe    = regexp.MustCompile(`(PS [A-Za-z]:[^>]*>\s*$|[A-Za-z]:\\[^>]*>\s*$|[$#%]\s*$)`)
)

func stripANSI(s string) string {
	clean := ansiStripRe.ReplaceAllString(s, "")
	clean = strings.ReplaceAll(clean, "\r", "")
	return clean
}

// detectAlmaTriage inspects trailing terminal output (Alma/herdr Smart Triage style)
// to turn CLI prompts into effortless 1-tap mobile buttons and async alerts.
func detectAlmaTriage(tailClean string) (status string, snippet string, actions []TermQuickAction) {
	lines := strings.Split(strings.TrimRight(tailClean, " \t\n"), "\n")
	var nonEmpty []string
	for _, ln := range lines {
		t := strings.TrimSpace(ln)
		if t != "" {
			nonEmpty = append(nonEmpty, t)
		}
	}
	if len(nonEmpty) == 0 {
		return "running", "", nil
	}
	lastLine := nonEmpty[len(nonEmpty)-1]
	window := lastLine
	if len(nonEmpty) >= 2 {
		window = nonEmpty[len(nonEmpty)-2] + " " + lastLine
	}
	snippet = lastLine
	if len([]rune(snippet)) > 48 {
		r := []rune(snippet)
		snippet = string(r[len(r)-48:])
	}

	if ynPromptRe.MatchString(window) {
		return "waiting_approval", snippet, []TermQuickAction{
			{Label: "批准 (Y)", Send: "y\r", Primary: true},
			{Label: "拒绝 (N)", Send: "n\r"},
			{Label: "回车默认", Send: "\r"},
		}
	}
	if choicePromptRe.MatchString(window) {
		return "waiting_approval", snippet, []TermQuickAction{
			{Label: "选 1", Send: "1\r", Primary: true},
			{Label: "选 2", Send: "2\r"},
			{Label: "选 3", Send: "3\r"},
			{Label: "↑", Send: "\x1b[A"},
			{Label: "↓", Send: "\x1b[B"},
			{Label: "确认 ↵", Send: "\r"},
		}
	}
	if pagerPromptRe.MatchString(lastLine) {
		return "waiting_approval", snippet, []TermQuickAction{
			{Label: "继续", Send: " ", Primary: true},
			{Label: "退出 (q)", Send: "q"},
		}
	}
	if shellIdleRe.MatchString(lastLine) {
		return "idle", snippet, nil
	}
	return "running", snippet, nil
}

func (tm *TermManager) ListSessions() []TermSessionInfo {
	tm.mu.RLock()
	defer tm.mu.RUnlock()
	out := make([]TermSessionInfo, 0, len(tm.order))
	for _, id := range tm.order {
		if ts, ok := tm.sessions[id]; ok {
			ts.mu.Lock()
			out = append(out, ts.snapshotInfoLocked())
			ts.mu.Unlock()
		}
	}
	return out
}

func (tm *TermManager) EnsureDefaultSession(cols, rows int) (TermSessionInfo, string, error) {
	tm.mu.RLock()
	if len(tm.order) > 0 {
		firstID := tm.order[0]
		ts := tm.sessions[firstID]
		tm.mu.RUnlock()
		if ts != nil && ts.alive.Load() {
			ts.mu.Lock()
			info := ts.snapshotInfoLocked()
			sb := string(ts.scrollback)
			ts.mu.Unlock()
			return info, sb, nil
		}
	} else {
		tm.mu.RUnlock()
	}
	info, err := tm.CreateSession("auto", "", cols, rows)
	if err != nil {
		return TermSessionInfo{}, "", err
	}
	_, sb, _ := tm.GetScrollback(info.ID)
	return info, sb, nil
}

func (tm *TermManager) CreateSession(shell, cwd string, cols, rows int) (TermSessionInfo, error) {
	if cols < 24 {
		cols = 80
	}
	if rows < 8 {
		rows = 26
	}
	if shell == "" {
		shell = "auto"
	}
	if cwd == "" {
		cwd = tm.defaultWD
	}

	bridgeExe := filepath.Join(tm.exeDir, "conpty_bridge.exe")
	var cmd *exec.Cmd
	if _, err := os.Stat(bridgeExe); err == nil {
		cmd = exec.Command(bridgeExe,
			"--cols", strconv.Itoa(cols),
			"--rows", strconv.Itoa(rows),
			"--shell", shell,
			"--cwd", cwd,
		)
	} else {
		// Fallback to direct PowerShell UTF-8 pipe if conpty_bridge.exe is absent
		cmd = exec.Command("powershell.exe", "-NoLogo", "-NoExit", "-Command",
			"[Console]::InputEncoding=[Console]::OutputEncoding=$OutputEncoding=[System.Text.UTF8Encoding]::new()")
	}
	cmd.Dir = cwd
	hideProcessWindow(cmd)

	stdin, err := cmd.StdinPipe()
	if err != nil {
		return TermSessionInfo{}, err
	}
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		return TermSessionInfo{}, err
	}
	cmd.Stderr = cmd.Stdout

	if err := cmd.Start(); err != nil {
		return TermSessionInfo{}, err
	}

	tm.mu.Lock()
	tm.nextNum++
	id := fmt.Sprintf("t%d", tm.nextNum)
	title := fmt.Sprintf("终端 %d", tm.nextNum)
	ts := &termSession{
		id:     id,
		title:  title,
		shell:  shell,
		cwd:    cwd,
		cmd:    cmd,
		stdin:  stdin,
		status: "running",
	}
	ts.alive.Store(true)
	tm.sessions[id] = ts
	tm.order = append(tm.order, id)
	tm.mu.Unlock()

	go tm.readLoop(ts, stdout)
	return ts.snapshotInfoLocked(), nil
}

func (tm *TermManager) readLoop(ts *termSession, r io.Reader) {
	buf := make([]byte, 4096)
	var utf8Rem []byte

	for {
		n, err := r.Read(buf)
		if n > 0 {
			combined := append(utf8Rem, buf[:n]...)
			validLen := len(combined)
			// Hold back incomplete trailing multi-byte UTF-8 sequence across read boundary
			for back := 1; back <= 3 && back <= len(combined); back++ {
				if utf8.Valid(combined[:len(combined)-back+1]) {
					validLen = len(combined) - back + 1
					break
				}
				if utf8.RuneStart(combined[len(combined)-back]) && !utf8.FullRune(combined[len(combined)-back:]) {
					validLen = len(combined) - back
					break
				}
			}
			chunk := string(combined[:validLen])
			utf8Rem = append([]byte(nil), combined[validLen:]...)

			if len(chunk) > 0 {
				ts.mu.Lock()
				ts.scrollback = append(ts.scrollback, chunk...)
				if len(ts.scrollback) > maxTermScrollbackBytes {
					cut := len(ts.scrollback) - maxTermScrollbackBytes
					for cut < len(ts.scrollback) && !utf8.RuneStart(ts.scrollback[cut]) {
						cut++
					}
					ts.scrollback = append([]byte(nil), ts.scrollback[cut:]...)
				}
				ts.triageSeq++
				seq := ts.triageSeq
				ts.mu.Unlock()

				if tm.onOutput != nil {
					tm.onOutput(ts.id, chunk)
				}

				// Debounced Alma Smart Triage evaluation after 280ms of output settle
				time.AfterFunc(280*time.Millisecond, func() {
					ts.mu.Lock()
					if ts.triageSeq != seq || !ts.alive.Load() {
						ts.mu.Unlock()
						return
					}
					tailStart := 0
					if len(ts.scrollback) > 900 {
						tailStart = len(ts.scrollback) - 900
						for tailStart < len(ts.scrollback) && !utf8.RuneStart(ts.scrollback[tailStart]) {
							tailStart++
						}
					}
					tail := stripANSI(string(ts.scrollback[tailStart:]))
					newStatus, snippet, actions := detectAlmaTriage(tail)
					prevStatus := ts.status
					ts.status = newStatus
					ts.snippet = snippet
					ts.actions = actions

					alertReason := ""
					if newStatus == "waiting_approval" && prevStatus != "waiting_approval" {
						alertReason = "waiting_approval"
					} else if newStatus == "idle" && prevStatus != "idle" && !ts.cmdStartAt.IsZero() && time.Since(ts.cmdStartAt) >= 3500*time.Millisecond {
						alertReason = "task_done"
						ts.cmdStartAt = time.Time{}
					}
					info := ts.snapshotInfoLocked()
					ts.mu.Unlock()

					if tm.onState != nil {
						tm.onState(info, alertReason)
					}
				})
			}
		}
		if err != nil {
			break
		}
	}

	ts.alive.Store(false)
	_ = ts.cmd.Wait()
	ts.mu.Lock()
	ts.status = "exited"
	ts.actions = nil
	info := ts.snapshotInfoLocked()
	ts.mu.Unlock()
	if tm.onState != nil {
		tm.onState(info, "")
	}
}

func (tm *TermManager) GetScrollback(id string) (TermSessionInfo, string, bool) {
	tm.mu.RLock()
	ts, ok := tm.sessions[id]
	tm.mu.RUnlock()
	if !ok {
		return TermSessionInfo{}, "", false
	}
	ts.mu.Lock()
	info := ts.snapshotInfoLocked()
	sb := string(ts.scrollback)
	ts.mu.Unlock()
	return info, sb, true
}

func (tm *TermManager) WriteInput(id string, data string) error {
	tm.mu.RLock()
	ts, ok := tm.sessions[id]
	tm.mu.RUnlock()
	if !ok || !ts.alive.Load() {
		return fmt.Errorf("terminal session not active")
	}

	var clearedInfo *TermSessionInfo
	ts.mu.Lock()
	if strings.ContainsAny(data, "\r\n") {
		ts.cmdStartAt = time.Now()
	}
	if len(ts.actions) > 0 || ts.status == "waiting_approval" {
		ts.actions = nil
		ts.status = "running"
		snap := ts.snapshotInfoLocked()
		clearedInfo = &snap
	}
	ts.mu.Unlock()

	if clearedInfo != nil && tm.onState != nil {
		tm.onState(*clearedInfo, "")
	}
	_, err := io.WriteString(ts.stdin, data)
	return err
}

func (tm *TermManager) Resize(id string, cols, rows int) {
	if cols < 20 || rows < 5 {
		return
	}
	tm.mu.RLock()
	ts, ok := tm.sessions[id]
	tm.mu.RUnlock()
	if !ok || !ts.alive.Load() {
		return
	}
	seq := fmt.Sprintf("\x1b]999;%d;%d\x07", cols, rows)
	_, _ = io.WriteString(ts.stdin, seq)
}

func (tm *TermManager) CloseSession(id string) {
	tm.mu.Lock()
	ts, ok := tm.sessions[id]
	if ok {
		delete(tm.sessions, id)
		nextOrder := tm.order[:0]
		for _, x := range tm.order {
			if x != id {
				nextOrder = append(nextOrder, x)
			}
		}
		tm.order = nextOrder
	}
	tm.mu.Unlock()
	if ok && ts != nil {
		ts.alive.Store(false)
		_ = ts.stdin.Close()
		if ts.cmd != nil && ts.cmd.Process != nil {
			_ = ts.cmd.Process.Kill()
		}
	}
}

func (tm *TermManager) CloseAll() {
	tm.mu.RLock()
	ids := append([]string(nil), tm.order...)
	tm.mu.RUnlock()
	for _, id := range ids {
		tm.CloseSession(id)
	}
}
