// Shared authentication helpers for every portal page.
//
// Note: these checks only decide what the browser shows. Real
// security is enforced in C++ on every API request (session, role
// and ownership), so calling the API directly cannot bypass it.

// Escape user text before putting it into HTML (XSS protection).
// Prefer textContent where possible; use this when building strings.
function escapeHtml(text) {
  return String(text ?? "")
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;")
    .replaceAll("'", "&#39;");
}

function roleHome(role) {
  if (role === "Admin") return "/admin/index.html";
  if (role === "Teacher") return "/teacher/index.html";
  return "/student/index.html";
}

// Passwords are permanent and only the Admin changes them, so
// after login everyone goes straight to their own portal home.
function redirectAfterLogin(user) {
  window.location.href = roleHome(user.role);
}

// Current user from the server, or null when not logged in.
// Other errors (for example database down) are rethrown so the page
// can show an error state instead of pretending to be logged out.
async function getMe() {
  try {
    return await api("/api/auth/me", { redirectOn401: false });
  } catch (error) {
    if (error.status === 401) return null;
    throw error;
  }
}

// Portal page guard: verifies session + role with the server and
// redirects to login (or the correct portal) when they do not match.
// Returns the user, or null when a redirect is already happening.
async function requirePortalRole(expectedRole) {
  const user = await getMe();
  if (!user) {
    window.location.href = "/index.html";
    return null;
  }
  if (user.role !== expectedRole) {
    window.location.href = roleHome(user.role);
    return null;
  }
  return user;
}

async function logout() {
  try {
    await api("/api/auth/logout", { method: "POST", redirectOn401: false });
  } catch {
    // Even if the request fails, leave the portal. The server-side
    // session also expires on its own.
  }
  setCsrfToken("");
  window.location.href = "/index.html";
}
