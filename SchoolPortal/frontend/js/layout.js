// Shared responsive layout for Admin, Teacher and Student.
//
// Desktop: every navigation item is in the left sidebar.
// Mobile: the sidebar is hidden and every item is in the top navbar
// hamburger menu. The current page is highlighted with aria-current.
//
// Every section is a real page link (item.href).

const PORTAL_NAV = {
  Admin: [
    { key: "home", label: "Dashboard", href: "/admin/index.html", text: "Total students, teachers, classes, today's attendance and unpaid fees." },
    { key: "students", label: "Students", href: "/admin/students.html", text: "Create, view, edit, deactivate and delete students." },
    { key: "teachers", label: "Teachers", href: "/admin/teachers.html", text: "Create, view, edit, deactivate and delete teachers." },
    { key: "classes", label: "Classes & Sections", href: "/admin/classes.html", text: "Classes and sections (full CRUD)." },
    { key: "subjects", label: "Subjects", href: "/admin/subjects.html", text: "Subjects with codes (full CRUD)." },
    { key: "assignments", label: "Assignments", href: "/admin/assignments.html", text: "Link teachers to classes and subjects; set the class teacher." },
    { key: "accounts", label: "Portal Accounts", href: "/admin/accounts.html", text: "Login IDs, permanent passwords, change and enable/disable accounts." },
    { key: "fees", label: "Fees", href: "/admin/fees.html", text: "Monthly fees, full/partial payments, vouchers and unpaid list." },
    { key: "timetable", label: "Timetable", href: "/admin/timetable.html", text: "Edit any class timetable and upload the official timetable PDF." },
    { key: "holidays", label: "Holidays", href: "/admin/holidays.html", text: "School-wide official holidays." },
    { key: "announcements", label: "Announcements", href: "/admin/announcements.html", text: "School-wide notices that expire after 24 hours." },
    { key: "reports", label: "Reports", href: "/admin/reports.html", text: "Attendance, fee and result reports with PDF/CSV export." },
    { key: "activity", label: "Activity Log", href: "/admin/activity.html", text: "Who changed attendance, results and fees, and when." },
    { key: "import-promote", label: "Import & Promote", href: "/admin/import-promote.html", text: "Import students from CSV and promote a class to the next class." },
  ],
  Teacher: [
    { key: "home", label: "Home", href: "/teacher/index.html", text: "Assigned classes, upcoming quiz reminders and today's attendance status." },
    { key: "attendance", label: "Class Attendance", href: "/teacher/attendance.html", text: "Mark P/A for your class; editing updates the same record." },
    { key: "student-info", label: "Student Info", href: "/teacher/students.html", text: "Roll number, student name, father name and contact, with search." },
    { key: "holidays", label: "Holidays", href: "/teacher/holidays.html", text: "Mark an official holiday for an assigned class." },
    { key: "results", label: "Results", href: "/teacher/results.html", text: "Add results per student and subject, then publish them." },
    { key: "quizzes", label: "Quizzes", href: "/teacher/quizzes.html", text: "Schedule, edit and delete quizzes for assigned classes." },
    { key: "timetable", label: "Timetable", href: "/teacher/timetable.html", text: "Weekly grid editor with clash warnings, draft and publish." },
    { key: "homework", label: "Homework Diary", href: "/teacher/homework.html", text: "Add, edit and delete homework with due dates." },
    { key: "announcements", label: "Announcements", href: "/teacher/announcements.html", text: "Notices for assigned classes; they expire after 24 hours." },
  ],
  Student: [
    { key: "home", label: "Home", href: "/student/index.html", text: "Your details, this month's attendance, subjects, quizzes and fee status." },
    { key: "result", label: "Result Card", href: "/student/result.html", text: "Download the result card PDF after the teacher publishes it." },
    { key: "timetable", label: "Timetable", href: "/student/timetable.html", text: "Weekly class timetable with PDF download." },
    { key: "attendance", label: "Attendance", href: "/student/attendance.html", text: "Monthly calendar with present, absent and holiday days." },
    { key: "announcements", label: "Announcements", href: "/student/announcements.html", text: "Teacher notices, visible for 24 hours." },
    { key: "homework", label: "Homework Diary", href: "/student/homework.html", text: "Homework by date and subject, with due dates." },
    { key: "fees", label: "Fees", href: "/student/fees.html", text: "Monthly fee status, payment history and fee voucher download." },
  ],
};

// One consistent line-icon set (inline SVG, no emoji icons).
// Decorative only; the text label carries the meaning.
const NAV_ICON_PATHS = {
  home: '<path d="M3 11l9-8 9 8"/><path d="M5 10v10h14V10"/>',
  students: '<circle cx="9" cy="8" r="3.5"/><path d="M2.5 20c.8-3.2 3.4-5 6.5-5s5.7 1.8 6.5 5"/><path d="M16 5a3.5 3.5 0 0 1 0 6.6M18.5 15.4c1.6.7 2.7 2.2 3 4.6"/>',
  teachers: '<path d="M12 4L2 9l10 5 10-5z"/><path d="M6 11.5V16c0 1.7 2.7 3 6 3s6-1.3 6-3v-4.5"/><path d="M22 9v5"/>',
  classes: '<rect x="3" y="4" width="18" height="16" rx="2"/><path d="M3 9h18M8 4v16"/>',
  subjects: '<path d="M4 5a2 2 0 0 1 2-2h14v16H6a2 2 0 0 0-2 2z"/><path d="M4 19a2 2 0 0 1 2-2h14"/>',
  assignments: '<path d="M10 14a5 5 0 0 0 7 0l3-3a5 5 0 0 0-7-7l-1.5 1.5"/><path d="M14 10a5 5 0 0 0-7 0l-3 3a5 5 0 0 0 7 7L12.5 18.5"/>',
  accounts: '<circle cx="8" cy="15" r="4.5"/><path d="M11.5 11.5L20 3M16 7l3 3"/>',
  fees: '<rect x="2.5" y="6" width="19" height="12" rx="2"/><circle cx="12" cy="12" r="2.6"/><path d="M6 9.5h.01M18 14.5h.01"/>',
  timetable: '<rect x="3" y="5" width="18" height="16" rx="2"/><path d="M3 10h18M8 3v4M16 3v4M7 14h4M7 17h7"/>',
  holidays: '<circle cx="12" cy="12" r="4"/><path d="M12 2.5v2.5M12 19v2.5M2.5 12H5M19 12h2.5M5 5l1.8 1.8M17.2 17.2L19 19M19 5l-1.8 1.8M6.8 17.2L5 19"/>',
  announcements: '<path d="M3 11v3l13 5V5L3 11z"/><path d="M7 13.5V18a2 2 0 0 0 4 0v-3.2M19.5 9a4.5 4.5 0 0 1 0 7"/>',
  reports: '<path d="M4 20V10M10 20V4M16 20v-8M22 20H2"/>',
  activity: '<path d="M3 12h4l2.5-6 4 12L16 12h5"/>',
  "import-promote": '<path d="M12 3v12M7 10l5 5 5-5"/><path d="M4 19h16"/>',
  attendance: '<rect x="4" y="5" width="16" height="16" rx="2"/><path d="M8 3v4M16 3v4M4 10h16M9 16l2 2 4-4"/>',
  "student-info": '<circle cx="11" cy="11" r="6.5"/><path d="M16 16l5 5"/>',
  results: '<circle cx="12" cy="9" r="6"/><path d="M8.5 14L7 21l5-2.6L17 21l-1.5-7"/>',
  quizzes: '<circle cx="12" cy="12" r="9"/><path d="M9.5 9.2A2.6 2.6 0 1 1 12 12.4V14M12 17.5h.01"/>',
  homework: '<path d="M5 3h11l3 3v15H5z"/><path d="M9 9h6M9 13h6M9 17h4"/>',
  result: '<circle cx="12" cy="9" r="6"/><path d="M8.5 14L7 21l5-2.6L17 21l-1.5-7"/>',
  "change-password": '<rect x="5" y="11" width="14" height="9" rx="2"/><path d="M8 11V8a4 4 0 0 1 8 0v3"/>',
  logout: '<path d="M9 21H6a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h3"/><path d="M16 17l5-5-5-5M21 12H9"/>',
};
function navIcon(key) {
  const path = NAV_ICON_PATHS[key] || NAV_ICON_PATHS.home;
  return '<svg class="nav-icon" width="19" height="19" viewBox="0 0 24 24" ' +
    'fill="none" stroke="currentColor" stroke-width="1.8" ' +
    'stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">' +
    path + '</svg>';
}

// Mobile stacked-card tables: copy each column heading into the
// cell's data-label so css/layout.css can show it on phones.
// Timetable grids and the attendance calendar are not .table-wrap,
// so they keep their grid shape.
function labelTableCells(root) {
  (root || document).querySelectorAll(".table-wrap table").forEach((table) => {
    const headings = [...table.querySelectorAll("thead th")].map(
      (th) => th.textContent.trim());
    if (!headings.length) return;
    table.querySelectorAll("tbody tr").forEach((row) => {
      [...row.children].forEach((cell, index) => {
        if (cell.tagName === "TD" && !cell.dataset.label) {
          cell.dataset.label = headings[index] || "";
        }
      });
    });
  });
}
document.addEventListener("DOMContentLoaded", () => {
  labelTableCells(document);
  // Pages render rows after API calls; keep labels in sync.
  new MutationObserver(() => labelTableCells(document))
    .observe(document.body, { childList: true, subtree: true });
});

function buildNavList(user, activeKey) {
  const home = roleHome(user.role);
  const items = PORTAL_NAV[user.role].map((item) => {
    const href = item.href || home;
    const current = item.key === activeKey;
    return `<li><a class="nav-link${current ? " nav-link--current" : ""}" ` +
      `href="${href}" data-nav-key="${item.key}"` +
      `${current ? ' aria-current="page"' : ""}>${navIcon(item.key)}` +
      `<span>${escapeHtml(item.label)}</span></a></li>`;
  });

  // No Change Password: passwords are permanent and only the
  // Admin changes teacher/student passwords.
  items.push(
    `<li><button type="button" class="nav-link nav-link--button" ` +
    `data-action="logout">${navIcon("logout")}<span>Logout</span></button></li>`);

  return `<ul class="nav-list">${items.join("")}</ul>`;
}

// Fills the sidebar + mobile menu of a portal page and wires the
// hamburger and logout buttons. The page provides:
//   <aside id="sidebar"></aside>
//   <button id="menu-button">, <nav id="mobile-nav" hidden>
//   <span id="topbar-user">, <h1 id="page-title">
function initLayout(user, pageTitle, activeKey) {
  document.title = `${pageTitle} - School Management System`;

  const sidebar = document.getElementById("sidebar");
  sidebar.innerHTML =
    `<div class="brand"><span class="brand-mark" aria-hidden="true">S</span>` +
    `<span>School Management<br>System</span></div>` +
    `<p class="sidebar-user"><strong>${escapeHtml(user.displayName)}</strong>` +
    `<span>${escapeHtml(user.role)} · ${escapeHtml(user.loginId)}</span></p>` +
    `<nav aria-label="${escapeHtml(user.role)} portal">${buildNavList(user, activeKey)}</nav>`;

  const mobileNav = document.getElementById("mobile-nav");
  mobileNav.innerHTML =
    `<p class="sidebar-user"><strong>${escapeHtml(user.displayName)}</strong>` +
    `<span>${escapeHtml(user.role)} · ${escapeHtml(user.loginId)}</span></p>` +
    buildNavList(user, activeKey);

  const title = document.getElementById("page-title");
  if (title) title.textContent = pageTitle;
  const topbarUser = document.getElementById("topbar-user");
  if (topbarUser) {
    topbarUser.textContent = `${user.displayName} (${user.role})`;
  }

  const menuButton = document.getElementById("menu-button");
  menuButton.addEventListener("click", () => {
    const open = mobileNav.hidden;
    mobileNav.hidden = !open;
    menuButton.setAttribute("aria-expanded", String(open));
  });

  document.querySelectorAll('[data-action="logout"]').forEach((button) => {
    button.addEventListener("click", logout);
  });

  highlightNavFromHash(activeKey);
  window.addEventListener("hashchange", () => highlightNavFromHash(activeKey));
}

// Highlight the nav item for the current page (activeKey). Real
// pages are highlighted by their activeKey, never by a URL hash.
function highlightNavFromHash(defaultKey) {
  document.querySelectorAll("[data-nav-key]").forEach((link) => {
    const current = link.dataset.navKey === defaultKey;
    link.classList.toggle("nav-link--current", current);
    if (current) link.setAttribute("aria-current", "page");
    else link.removeAttribute("aria-current");
  });
}

// Renders a portal home: real account data on top, then one link
// card per section of the portal.
function renderPortalHome(container, user) {
  const expiry = user.sessionExpiresAtUtc
    ? new Date(user.sessionExpiresAtUtc).toLocaleString()
    : "-";
  const cards = PORTAL_NAV[user.role]
    .filter((item) => item.key !== "home")
    .map((item) =>
      `<section class="card tool-card" id="${item.key}" ` +
      `aria-labelledby="${item.key}-heading">` +
      `<h3 id="${item.key}-heading">${escapeHtml(item.label)}</h3>` +
      `<p>${escapeHtml(item.text)}</p>` +
      `<p><a class="button-link button-link--secondary" ` +
      `href="${item.href}">Open ${escapeHtml(item.label)}</a></p></section>`)
    .join("");

  container.innerHTML =
    `<section class="card" aria-labelledby="welcome-heading">` +
    `<h2 id="welcome-heading">Welcome, ${escapeHtml(user.displayName)}</h2>` +
    `<p class="muted">You are logged in to the ${escapeHtml(user.role)} portal ` +
    `as ${escapeHtml(user.loginId)}. Session expires: ${escapeHtml(expiry)}.</p>` +
    `<p>Use the navigation, or open a section below.</p>` +
    `</section><div class="card-grid">${cards}</div>`;
}
