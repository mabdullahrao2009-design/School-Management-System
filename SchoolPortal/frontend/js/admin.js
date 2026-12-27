// Shared Admin portal helpers. Every admin page loads
// api.js, auth.js, layout.js and then this file.
//
// - initAdminPage(): session/role guard + app-shell layout.
// - Status area for success/error feedback (role=status / alert).
// - Native <dialog> confirm + modal form helpers with focus care.
// - Paginated, searchable list controller for the data tables.
// - <select> options loaded from the real admin APIs only.
// - Form validation: inline errors + error summary, input preserved.
// All user text goes through textContent or escapeHtml - never raw
// into innerHTML.

const ADMIN_PAGE_SIZE = 10;

// Verify the Admin session with the server, build the shell layout
// and return the user (null when a redirect is already happening).
async function initAdminPage(title, activeKey) {
  const user = await requirePortalRole("Admin");
  if (!user) return null;
  initLayout(user, title, activeKey);
  return user;
}

// Full-page error state (used when the session check itself fails).
function showAdminPageError(error) {
  const content = document.getElementById("content");
  content.setAttribute("aria-busy", "false");
  content.innerHTML =
    '<section class="card state state--error" role="alert">' +
    "<h2>Could not load this page</h2><p>" +
    escapeHtml(error.message) +
    '</p><p><a href="/index.html">Go to login</a></p></section>';
}

// ---------- Small utilities ----------

function debounce(fn, waitMs) {
  let timer = null;
  return (...args) => {
    clearTimeout(timer);
    timer = setTimeout(() => fn(...args), waitMs || 300);
  };
}

// Build "?search=ali&page=2" from an object, skipping empty values
// (undefined, null, "" and false - so includeInactive only appears
// when it is true).
function buildQuery(params) {
  const search = new URLSearchParams();
  Object.entries(params || {}).forEach(([key, value]) => {
    if (value === undefined || value === null || value === "" || value === false) return;
    search.set(key, value === true ? "true" : String(value));
  });
  const text = search.toString();
  return text ? `?${text}` : "";
}

// Create an element with safe text content.
function el(tag, text, className) {
  const node = document.createElement(tag);
  if (text !== undefined && text !== null) node.textContent = String(text);
  if (className) node.className = className;
  return node;
}

function formatDate(value) {
  if (!value) return "-";
  const dateOnly = String(value).slice(0, 10);
  const parsed = new Date(`${dateOnly}T00:00:00`);
  if (Number.isNaN(parsed.getTime())) return String(value);
  return parsed.toLocaleDateString(undefined, {
    day: "numeric", month: "short", year: "numeric",
  });
}

function formatDateTime(value) {
  if (!value) return "-";
  const parsed = new Date(value);
  if (Number.isNaN(parsed.getTime())) return String(value);
  return parsed.toLocaleString(undefined, {
    day: "numeric", month: "short", year: "numeric",
    hour: "numeric", minute: "2-digit",
  });
}

function formatRupees(amount) {
  const number = Number(amount) || 0;
  return `Rs. ${number.toLocaleString("en-PK", { maximumFractionDigits: 2 })}`;
}

// classNames may arrive as an array or a ready-made string.
function joinNames(value) {
  if (Array.isArray(value)) return value.filter(Boolean).join(", ");
  return value ? String(value) : "";
}

// ---------- Status / toast area ----------

// One status area per page, created at the top of <main> on first
// use. Success uses role=status, errors role=alert.
function showStatus(message, type) {
  let area = document.getElementById("page-status");
  if (!area) {
    area = el("div", null, "page-status");
    area.id = "page-status";
    const content = document.getElementById("content");
    content.insertBefore(area, content.firstChild);
  }
  area.className = `page-status page-status--${type === "error" ? "error" : "success"}`;
  area.setAttribute("role", type === "error" ? "alert" : "status");
  area.textContent = "";
  area.appendChild(el("span", message));
  const close = el("button", "Dismiss", "status-close");
  close.type = "button";
  close.setAttribute("aria-label", "Dismiss message");
  close.addEventListener("click", () => { area.textContent = ""; area.className = "page-status"; });
  area.appendChild(close);
  area.scrollIntoView({ block: "nearest" });
}

function showSuccess(message) { showStatus(message, "success"); }
function showError(message) { showStatus(message, "error"); }

// ---------- Badges ----------

function badge(text, kind) {
  return el("span", text, `badge badge--${kind || "info"}`);
}

function statusBadge(isActive, activeLabel, inactiveLabel) {
  return isActive
    ? badge(activeLabel || "Active", "active")
    : badge(inactiveLabel || "Inactive", "inactive");
}

// Account cell content: Login ID, "No account", plus a Disabled
// badge when the account exists but is switched off.
function accountCell(item) {
  const cell = document.createElement("td");
  if (!item.loginId) {
    cell.appendChild(el("span", "No account", "muted"));
    return cell;
  }
  cell.appendChild(el("span", item.loginId));
  if (item.accountIsActive === false) {
    cell.appendChild(document.createTextNode(" "));
    cell.appendChild(badge("Disabled", "warning"));
  }
  return cell;
}

// ---------- Row action buttons ----------

function actionButton(label, ariaLabel, onClick, variant) {
  const button = el("button", label, `button-small${variant ? ` ${variant}` : ""}`);
  button.type = "button";
  button.setAttribute("aria-label", ariaLabel);
  button.addEventListener("click", onClick);
  return button;
}

function actionsCell(buttons) {
  const cell = document.createElement("td");
  const wrap = el("div", null, "row-actions");
  buttons.forEach((button) => wrap.appendChild(button));
  cell.appendChild(wrap);
  return cell;
}

// ---------- Dialogs ----------

const dialogReturnFocus = new WeakMap();

function openDialog(dialog, focusSelector) {
  dialogReturnFocus.set(dialog, document.activeElement);
  if (!dialog.open) dialog.showModal();
  const target = (focusSelector && dialog.querySelector(focusSelector)) ||
    dialog.querySelector("input, select, textarea, button");
  if (target) target.focus();
}

function closeDialog(dialog) {
  if (dialog.open) dialog.close();
  const back = dialogReturnFocus.get(dialog);
  if (back && document.contains(back)) back.focus();
}

// Confirmation dialog on native <dialog>: focus moves in (to the
// safe Cancel button for destructive actions), Escape closes,
// focus returns to the button that opened it. Resolves true/false.
function confirmDialog(options) {
  return new Promise((resolve) => {
    const dialog = el("dialog", null, "admin-dialog");
    dialog.setAttribute("aria-labelledby", "confirm-title");
    const body = el("div", null, "dialog-body");
    const heading = el("h2", options.title);
    heading.id = "confirm-title";
    body.appendChild(heading);
    body.appendChild(el("p", options.message));

    const actions = el("div", null, "dialog-actions");
    const cancel = el("button", options.cancelLabel || "Cancel", "button-secondary");
    cancel.type = "button";
    const confirm = el(
      "button",
      options.confirmLabel || "Confirm",
      options.danger ? "button-danger" : "");
    confirm.type = "button";
    actions.append(cancel, confirm);
    body.appendChild(actions);
    dialog.appendChild(body);
    document.body.appendChild(dialog);

    let settled = false;
    const finish = (result) => {
      if (settled) return;
      settled = true;
      closeDialog(dialog);
      dialog.remove();
      resolve(result);
    };
    cancel.addEventListener("click", () => finish(false));
    confirm.addEventListener("click", () => finish(true));
    dialog.addEventListener("cancel", () => finish(false)); // Escape key
    dialog.addEventListener("close", () => finish(false));

    openDialog(dialog);
    // Safe default focus: Cancel for destructive, Confirm otherwise.
    (options.danger ? cancel : confirm).focus();
  });
}

// Wire a modal form dialog: Cancel/close buttons ([data-close]),
// submit handling with busy state. onSubmit(form) may throw; the
// error is shown in the form and entered values are preserved.
function setupFormDialog(config) {
  const { dialog, form, onSubmit } = config;
  dialog.querySelectorAll("[data-close]").forEach((button) => {
    button.addEventListener("click", () => closeDialog(dialog));
  });
  dialog.addEventListener("cancel", () => {
    const back = dialogReturnFocus.get(dialog);
    if (back && document.contains(back)) back.focus();
  });
  form.addEventListener("submit", async (event) => {
    event.preventDefault();
    const submit = form.querySelector('[type="submit"]');
    const originalText = submit ? submit.textContent : "";
    if (submit) { submit.disabled = true; submit.textContent = "Saving..."; }
    try {
      await onSubmit(form);
    } catch (error) {
      showFormServerError(form, error.message);
    } finally {
      if (submit) { submit.disabled = false; submit.textContent = originalText; }
    }
  });
}

// ---------- Form errors ----------
// Each field has an inline error element: id="<formId>-<name>-error".
// The summary box is [data-error-summary] inside the form.

function fieldErrorElement(form, name) {
  return form.querySelector(`[data-error-for="${name}"]`) ||
    document.getElementById(`${form.id}-${name}-error`);
}

function clearFormErrors(form) {
  form.querySelectorAll(".field-error").forEach((node) => { node.textContent = ""; });
  form.querySelectorAll('[aria-invalid="true"]').forEach((node) => {
    node.removeAttribute("aria-invalid");
  });
  const summary = form.querySelector("[data-error-summary]");
  if (summary) { summary.hidden = true; summary.textContent = ""; }
}

// errors: { fieldName: "message" }. Shows the summary (focused),
// inline messages and aria-invalid, without clearing any input.
function showFormErrors(form, errors, summaryMessage) {
  clearFormErrors(form);
  const messages = [];
  Object.entries(errors).forEach(([name, message]) => {
    messages.push(message);
    const input = form.elements[name];
    if (input) input.setAttribute("aria-invalid", "true");
    const slot = fieldErrorElement(form, name);
    if (slot) slot.textContent = message;
  });
  const summary = form.querySelector("[data-error-summary]");
  if (summary) {
    summary.hidden = false;
    summary.textContent = "";
    summary.appendChild(el("p", summaryMessage || "Please fix the following:"));
    const list = document.createElement("ul");
    messages.forEach((message) => list.appendChild(el("li", message)));
    summary.appendChild(list);
    summary.focus();
  }
  return false;
}

// Server-side failure: message in the summary, inputs preserved.
function showFormServerError(form, message) {
  clearFormErrors(form);
  const summary = form.querySelector("[data-error-summary]");
  if (summary) {
    summary.hidden = false;
    summary.textContent = "";
    summary.appendChild(el("p", message));
    summary.focus();
  } else {
    showError(message);
  }
}

// Validate required fields (and email/password shape when present).
// rules: [{ name, label, required, email, password }].
// Returns true when valid; otherwise shows errors and returns false.
function validateForm(form, rules) {
  const errors = {};
  rules.forEach((rule) => {
    const input = form.elements[rule.name];
    const value = input ? String(input.value || "").trim() : "";
    if (rule.required && !value) {
      errors[rule.name] = `${rule.label} is required.`;
    } else if (value && rule.email && !/^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(value)) {
      errors[rule.name] = `${rule.label} must be a valid email address.`;
    } else if (value && rule.password &&
        (value.length < 8 || !/[A-Za-z]/.test(value) || !/[0-9]/.test(value))) {
      errors[rule.name] =
        `${rule.label} must be at least 8 characters with a letter and a number.`;
    }
  });
  if (Object.keys(errors).length) return showFormErrors(form, errors);
  clearFormErrors(form);
  return true;
}

// Read trimmed values for the named fields.
function formValues(form, names) {
  const values = {};
  names.forEach((name) => {
    const input = form.elements[name];
    values[name] = input ? String(input.value || "").trim() : "";
  });
  return values;
}

// ---------- Select options from the real APIs ----------

// Fill a <select> using textContent (safe). options:
// { placeholder, selectedValue } and items as { value, label }.
function fillSelect(select, items, options) {
  const opts = options || {};
  const previous = opts.selectedValue !== undefined
    ? String(opts.selectedValue) : select.value;
  select.textContent = "";
  if (opts.placeholder !== undefined) {
    const blank = el("option", opts.placeholder);
    blank.value = "";
    select.appendChild(blank);
  }
  items.forEach((item) => {
    const option = el("option", item.label);
    option.value = String(item.value);
    select.appendChild(option);
  });
  if (previous && [...select.options].some((o) => o.value === previous)) {
    select.value = previous;
  }
  return select;
}

async function fetchAll(path, params) {
  const data = await api(path + buildQuery({ page: 1, pageSize: 100, ...(params || {}) }));
  return data.items || [];
}

function inactiveSuffix(item) {
  return item.isActive === false ? " (Inactive)" : "";
}

async function loadClassOptions(select, options) {
  const opts = options || {};
  const items = await fetchAll("/api/admin/classes", {
    includeInactive: opts.includeInactive,
  });
  fillSelect(select, items.map((item) => ({
    value: item.id,
    label: `${item.className || item.name}${item.academicYear ? ` (${item.academicYear})` : ""}${inactiveSuffix(item)}`,
  })), opts);
  return items;
}

async function loadSectionOptions(select, options) {
  const opts = options || {};
  const items = await fetchAll("/api/admin/sections", {
    includeInactive: opts.includeInactive,
  });
  fillSelect(select, items.map((item) => ({
    value: item.id,
    label: `${item.name}${inactiveSuffix(item)}`,
  })), opts);
  return items;
}

async function loadSubjectOptions(select, options) {
  const opts = options || {};
  const items = await fetchAll("/api/admin/subjects", {
    includeInactive: opts.includeInactive,
  });
  fillSelect(select, items.map((item) => ({
    value: item.id,
    label: `${item.name}${inactiveSuffix(item)}`,
  })), opts);
  return items;
}

async function loadTeacherOptions(select, options) {
  const opts = options || {};
  const items = await fetchAll("/api/admin/teachers", {
    includeInactive: opts.includeInactive,
  });
  fillSelect(select, items.map((item) => ({
    value: item.id,
    label: `${item.fullName}${inactiveSuffix(item)}`,
  })), opts);
  return items;
}

async function loadStudentOptions(select, options) {
  const opts = options || {};
  const items = await fetchAll("/api/admin/students", {
    includeInactive: opts.includeInactive,
  });
  fillSelect(select, items.map((item) => ({
    value: item.id,
    label: `${item.fullName}${item.className ? ` - ${item.className}` : ""}${inactiveSuffix(item)}`,
  })), opts);
  return items;
}

// ---------- Paginated list controller ----------

function renderPagination(container, state, onPage) {
  container.textContent = "";
  const previous = el("button", "Previous", "button-secondary");
  previous.type = "button";
  previous.disabled = state.page <= 1;
  previous.setAttribute("aria-label", "Previous page");
  previous.addEventListener("click", () => onPage(state.page - 1));

  const info = el("span",
    `Page ${state.page} of ${Math.max(state.totalPages, 1)} · ${state.total} records`,
    "page-info");

  const next = el("button", "Next", "button-secondary");
  next.type = "button";
  next.disabled = state.page >= state.totalPages;
  next.setAttribute("aria-label", "Next page");
  next.addEventListener("click", () => onPage(state.page + 1));

  container.append(previous, info, next);
}

function tableStateRow(tbody, colCount, kind, message, onRetry) {
  tbody.textContent = "";
  const row = document.createElement("tr");
  const cell = document.createElement("td");
  cell.colSpan = colCount;
  const box = el("div", null,
    `table-state${kind === "error" ? " table-state--error" : ""}`);
  box.setAttribute("role", kind === "error" ? "alert" : "status");
  box.appendChild(el("p", message));
  if (kind === "error" && onRetry) {
    const retry = el("button", "Try again", "button-secondary");
    retry.type = "button";
    retry.addEventListener("click", onRetry);
    box.appendChild(retry);
  }
  cell.appendChild(box);
  row.appendChild(cell);
  tbody.appendChild(row);
}

// config: {
//   section (aria-busy target), tbody, pagination, colCount,
//   emptyMessage, fetchPage(state) -> list response,
//   renderRow(item) -> <tr>
// }
// state: { page, pageSize, total, totalPages, search, filters }
function createListController(config) {
  const state = {
    page: 1,
    pageSize: config.pageSize || ADMIN_PAGE_SIZE,
    total: 0,
    totalPages: 1,
    search: "",
    filters: {},
  };

  async function load() {
    if (config.section) config.section.setAttribute("aria-busy", "true");
    tableStateRow(config.tbody, config.colCount, "loading", "Loading...");
    try {
      const data = await config.fetchPage(state);
      state.total = data.total || 0;
      state.totalPages = data.totalPages || 1;
      state.page = data.page || state.page;
      const items = data.items || [];
      // Deleted the last row of a later page: step back one page.
      if (!items.length && state.page > 1 && state.total > 0) {
        state.page -= 1;
        return load();
      }
      if (!items.length) {
        tableStateRow(config.tbody, config.colCount, "empty",
          config.emptyMessage || "No records found.");
      } else {
        config.tbody.textContent = "";
        items.forEach((item) => config.tbody.appendChild(config.renderRow(item)));
      }
      renderPagination(config.pagination, state, (page) => {
        state.page = page;
        load();
      });
    } catch (error) {
      tableStateRow(config.tbody, config.colCount, "error",
        `Could not load records: ${error.message}`, load);
      renderPagination(config.pagination, state, () => {});
    } finally {
      if (config.section) config.section.setAttribute("aria-busy", "false");
    }
  }

  return {
    state,
    load,
    refresh() { return load(); },
    resetAndLoad() { state.page = 1; return load(); },
    setSearch(value) { state.search = value; state.page = 1; return load(); },
    setFilter(key, value) {
      state.filters[key] = value;
      state.page = 1;
      return load();
    },
  };
}

// Wire a search input (debounced) to a list controller.
function wireSearch(input, controller) {
  input.addEventListener("input", debounce(() => {
    controller.setSearch(input.value.trim());
  }, 300));
}

// ---------- Common record actions ----------

// Deactivate/reactivate with confirmation, then refresh + feedback.
// config: { url, name, isActive, activeVerb, inactiveVerb, onDone }
async function toggleRecordStatus(config) {
  const verb = config.isActive
    ? (config.inactiveVerb || "Deactivate")
    : (config.activeVerb || "Reactivate");
  const confirmed = await confirmDialog({
    title: `${verb} ${config.name}?`,
    message: config.isActive
      ? `${config.name} will be marked inactive. The record and its history are kept, and you can reactivate it later.`
      : `${config.name} will become active again.`,
    confirmLabel: verb,
    danger: config.isActive,
  });
  if (!confirmed) return;
  try {
    const data = await api(`${config.url}/status`, {
      method: "PUT",
      body: { isActive: !config.isActive },
    });
    showSuccess(data.message || `${config.name} ${config.isActive ? "deactivated" : "reactivated"}.`);
    await config.onDone();
  } catch (error) {
    showError(error.message);
  }
}

// Delete with confirmation, then refresh + feedback.
// config: { url, name, detail, onDone }
async function deleteRecord(config) {
  const confirmed = await confirmDialog({
    title: `Delete ${config.name}?`,
    message: config.detail ||
      `This permanently deletes ${config.name}. This cannot be undone. ` +
      "If the record has linked history, deactivate it instead.",
    confirmLabel: "Delete",
    danger: true,
  });
  if (!confirmed) return;
  try {
    const data = await api(config.url, { method: "DELETE" });
    showSuccess(data.message || `${config.name} deleted.`);
    await config.onDone();
  } catch (error) {
    showError(error.message);
  }
}

// ---------- Fees, reports and other shared helpers ----------

const ADMIN_MONTH_NAMES = [
  "January", "February", "March", "April", "May", "June",
  "July", "August", "September", "October", "November", "December",
];
const ADMIN_MONTH_SHORT = ADMIN_MONTH_NAMES.map((name) => name.slice(0, 3));
const WEEKDAY_NAMES = ["Monday", "Tuesday", "Wednesday", "Thursday", "Friday"];

// Today's date in Pakistan (UTC+5) as "YYYY-MM-DD", whatever timezone
// the browser is in. nowMs is only for tests.
function pakistanToday(nowMs) {
  const now = nowMs === undefined ? Date.now() : nowMs;
  return new Date(now + 5 * 60 * 60 * 1000).toISOString().slice(0, 10);
}

function currentPakistanMonthYear(nowMs) {
  const today = pakistanToday(nowMs);
  return { month: Number(today.slice(5, 7)), year: Number(today.slice(0, 4)) };
}

function monthLabel(month, year) {
  const name = ADMIN_MONTH_NAMES[Number(month) - 1];
  return name ? `${name} ${year}` : `${month}/${year}`;
}

// Fill a month <select> (values 1-12). options: { allLabel, selected }
function fillMonthSelect(select, options) {
  const opts = options || {};
  const items = ADMIN_MONTH_NAMES.map((name, index) => ({
    value: index + 1, label: name,
  }));
  fillSelect(select, items, {
    placeholder: opts.allLabel,
    selectedValue: opts.selected === undefined ? "" : opts.selected,
  });
}

// Fill a year <select> around the current Pakistan year.
function fillYearSelect(select, options) {
  const opts = options || {};
  const current = currentPakistanMonthYear().year;
  const years = [];
  for (let year = current + 1; year >= current - 5; year -= 1) years.push(year);
  if (opts.selected && !years.includes(Number(opts.selected))) {
    years.push(Number(opts.selected));
    years.sort((a, b) => b - a);
  }
  fillSelect(select, years.map((year) => ({ value: year, label: String(year) })), {
    placeholder: opts.allLabel,
    selectedValue: opts.selected === undefined ? "" : opts.selected,
  });
}

// "5h 20m left" / "45m left" / "Expired" from a minute count.
function formatTimeLeft(minutes) {
  const total = Math.floor(Number(minutes));
  if (!Number.isFinite(total) || total <= 0) return "Expired";
  const hours = Math.floor(total / 60);
  const mins = total % 60;
  if (hours && mins) return `${hours}h ${mins}m left`;
  if (hours) return `${hours}h left`;
  return `${mins}m left`;
}

function formatPercentage(value) {
  if (value === null || value === undefined) return "-";
  const number = Number(value);
  if (!Number.isFinite(number)) return "-";
  return `${Math.round(number * 10) / 10}%`;
}

function formatFileSize(bytes) {
  const size = Number(bytes);
  if (!Number.isFinite(size) || size < 0) return "-";
  if (size < 1024) return `${size} B`;
  if (size < 1024 * 1024) return `${Math.round(size / 102.4) / 10} KB`;
  return `${Math.round(size / (1024 * 102.4)) / 10} MB`;
}

// Badge kind for a fee status. The badge always shows the status
// text itself, so colour is never the only signal.
function feeStatusKind(status) {
  if (status === "Paid") return "active";
  if (status === "Partially Paid") return "warning";
  if (status === "Unpaid") return "danger";
  return "inactive";
}

function feeStatusBadge(status) {
  return badge(status || "-", feeStatusKind(status));
}

// A fee voucher is offered only while money is still owed.
function feeNeedsVoucher(status) {
  return status === "Unpaid" || status === "Partially Paid";
}

// Scope badge for holidays / announcements: school-wide vs one class.
function scopeBadge(item) {
  const scope = String((item && item.scope) || "").toLowerCase();
  if (scope.includes("school") || (item && !item.classId && !item.classLabel)) {
    return badge("School-wide", "info");
  }
  return badge(item.classLabel ? `Class ${item.classLabel}` : "Class", "warning");
}

// Clear message box. kind: info | warning | success | error.
function banner(message, kind) {
  const box = el("div", null, `banner banner--${kind || "info"}`);
  box.setAttribute("role", kind === "error" ? "alert" : "status");
  box.appendChild(el("p", message));
  return box;
}

function errorBox(message, onRetry) {
  const box = banner(message, "error");
  if (onRetry) {
    const retry = el("button", "Try again", "button-secondary");
    retry.type = "button";
    retry.addEventListener("click", onRetry);
    box.appendChild(retry);
  }
  return box;
}

// Disable a button while a request runs, restoring its label after.
function setButtonBusy(button, busy, busyText) {
  if (!button) return;
  if (busy) {
    if (button.dataset.originalText === undefined) {
      button.dataset.originalText = button.textContent;
    }
    button.disabled = true;
    if (busyText) button.textContent = busyText;
  } else {
    button.disabled = false;
    if (button.dataset.originalText !== undefined) {
      button.textContent = button.dataset.originalText;
      delete button.dataset.originalText;
    }
  }
}

// Inline field error (timetable cell editor mirrors the teacher page).
function setFieldError(input, errorElement, message) {
  if (errorElement) errorElement.textContent = message || "";
  if (!input) return;
  if (message) input.setAttribute("aria-invalid", "true");
  else input.removeAttribute("aria-invalid");
}

// ---------- CSV export ----------

// One CSV cell: quote when it contains a comma, quote or newline,
// doubling inner quotes (RFC 4180).
function csvEscapeCell(value) {
  const text = value === null || value === undefined ? "" : String(value);
  return /[",\r\n]/.test(text) ? `"${text.replaceAll('"', '""')}"` : text;
}

// Full CSV text with a UTF-8 BOM so Excel opens Urdu names correctly.
function buildCsv(head, rows) {
  const lines = [head, ...(rows || [])]
    .map((row) => row.map(csvEscapeCell).join(","));
  return "\uFEFF" + lines.join("\r\n") + "\r\n";
}

function downloadBlob(blob, filename) {
  const url = URL.createObjectURL(blob);
  const link = document.createElement("a");
  link.href = url;
  link.download = filename;
  document.body.appendChild(link);
  link.click();
  link.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function downloadCsv(filename, head, rows) {
  downloadBlob(
    new Blob([buildCsv(head, rows)], { type: "text/csv;charset=utf-8" }),
    filename);
}

// ---------- Audit-log details ----------

// Render an audit details value as readable "key: value" text.
// Prefers the server's detailsText; falls back to flattening the
// details object. Always plain text (callers use textContent).
function formatAuditDetails(item) {
  if (!item) return "-";
  if (item.detailsText) return String(item.detailsText);
  const details = item.details;
  if (details === null || details === undefined || details === "") return "-";
  if (typeof details !== "object") return String(details);
  const parts = Object.entries(details).map(([key, value]) => {
    const text = value !== null && typeof value === "object"
      ? JSON.stringify(value)
      : String(value ?? "-");
    return `${key}: ${text}`;
  });
  return parts.length ? parts.join("; ") : "-";
}

// ---------- Timetable time helpers (mirror teacher.js) ----------

function timeToMinutes(value) {
  const match = /^(\d{1,2}):(\d{2})/.exec(String(value || ""));
  if (!match) return null;
  const hours = Number(match[1]);
  const mins = Number(match[2]);
  if (hours > 23 || mins > 59) return null;
  return hours * 60 + mins;
}

function minutesToTime(total) {
  const clamped = Math.max(0, Math.min(23 * 60 + 59, Math.round(total)));
  const pad = (n) => String(n).padStart(2, "0");
  return `${pad(Math.floor(clamped / 60))}:${pad(clamped % 60)}`;
}

// Client-side overlap check, same { dayOfWeek, message } shape the
// server uses for warnings/clashes.
function findTimetableOverlaps(entries) {
  const list = (Array.isArray(entries) ? entries : [])
    .map((entry) => ({
      ...entry,
      start: timeToMinutes(entry.startTime),
      end: timeToMinutes(entry.endTime),
    }))
    .filter((entry) => entry.start !== null && entry.end !== null && entry.end > entry.start)
    .sort((a, b) => a.dayOfWeek - b.dayOfWeek || a.start - b.start);
  const warnings = [];
  for (let i = 0; i < list.length; i += 1) {
    for (let j = i + 1; j < list.length; j += 1) {
      const a = list[i];
      const b = list[j];
      if (a.dayOfWeek !== b.dayOfWeek) break;
      if (a.start < b.end && b.start < a.end) {
        const day = WEEKDAY_NAMES[a.dayOfWeek - 1] || `Day ${a.dayOfWeek}`;
        warnings.push({
          dayOfWeek: a.dayOfWeek,
          message: `${day}: Period ${a.periodNumber} (${minutesToTime(a.start)}-${minutesToTime(a.end)}) ` +
            `overlaps Period ${b.periodNumber} (${minutesToTime(b.start)}-${minutesToTime(b.end)}).`,
        });
      }
    }
  }
  return warnings;
}

function subjectLabel(subject) {
  if (!subject) return "-";
  return String(subject.name || subject.subjectName || "-");
}

// Admin-only password change for a student/teacher record.
// Passwords are permanent; nobody can change their own password.
function adminSetPassword(personType, personId, personName) {
  const dialog = document.createElement("dialog");
  dialog.className = "admin-dialog";
  dialog.innerHTML =
    '<div class="dialog-body">' +
    "<h2>Set Password</h2>" +
    `<p class="section-note">Set a new permanent password for ` +
    `${escapeHtml(personName)}. They will be logged out everywhere.</p>` +
    '<form novalidate><div class="field">' +
    '<label>New password <span class="required-mark">*</span></label>' +
    '<input type="text" name="password" autocomplete="off" required>' +
    '<p class="field-hint">At least 8 characters, with a letter ' +
    "and a number. This password will stay permanent.</p>" +
    '<p class="field-error" hidden></p></div>' +
    '<div class="dialog-actions">' +
    '<button type="button" class="button-secondary" data-cancel>Cancel</button>' +
    '<button type="submit">Set Password</button></div></form></div>';
  document.body.appendChild(dialog);
  const form = dialog.querySelector("form");
  const errorBox = dialog.querySelector(".field-error");
  dialog.querySelector("[data-cancel]").addEventListener("click", () => {
    dialog.close();
  });
  dialog.addEventListener("close", () => dialog.remove());
  form.addEventListener("submit", async (event) => {
    event.preventDefault();
    const password = form.elements.password.value;
    try {
      const data = await api(
        `/api/admin/${personType}/${encodeURIComponent(personId)}/password`,
        { method: "PUT", body: { password } });
      dialog.close();
      showSuccess(data.message || "Password changed.");
    } catch (error) {
      errorBox.textContent = error.message;
      errorBox.hidden = false;
    }
  });
  dialog.showModal();
  form.elements.password.focus();
}
