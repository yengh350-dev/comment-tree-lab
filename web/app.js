const byId = (id) => document.getElementById(id);
const list = byId("threads");
const search = byId("search");
const form = byId("compose");
const author = byId("author");
const body = byId("body");
const dialog = byId("delete-dialog");
const topicSelect = byId("topic-select");
const trashToggle = byId("trash-toggle");
const drafts = new Map();
const collapseByTopic = new Map();
const topics = new Map();
byId("stats-panel").open = !window.matchMedia("(max-width: 560px)").matches;
const sortButtons = Array.from(document.querySelectorAll("[data-order]"));
const timeFormat = new Intl.DateTimeFormat("zh-CN", {
  month: "numeric", day: "numeric", hour: "2-digit", minute: "2-digit",
});

let comments = [];
let archived = [];
let pinned = 0;
let topic = "ride";
let collapsed = new Set();
let trashOpen = false;
let replyAfterLoad = 0;
let order = "hot";
let replyTo = null;
let deleting = null;
let loadingVersion = 0;
let mutating = false;

function el(tag, text, className) {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  if (className) node.className = className;
  return node;
}

function action(text, operation, id, className) {
  const button = el("button", text, className);
  button.type = "button";
  button.dataset.action = operation;
  button.dataset.id = id;
  return button;
}

function message(value, error = false) {
  const region = byId("feedback");
  region.dataset.error = String(error);
  region.textContent = value;
}

function setReply(node) {
  replyTo = node;
  byId("compose-title").textContent = node ? `回复 ${node.author} · #${node.id}` : "写评论";
  byId("cancel-reply").hidden = !node;
  byId("submit").textContent = node ? "发送回复" : "发布";
  body.placeholder = node ? "写下你的回复…" : "聊聊你的想法…";
}

function renderStats(stats) {
  byId("total").textContent = trashOpen ? archived.length : stats.total;
  byId("total").setAttribute("aria-label", trashOpen ? "回收站分支数" : "评论总数");
  byId("stat-roots").textContent = stats.roots;
  byId("stat-replies").textContent = stats.replies;
  byId("stat-average").textContent = stats.average.toFixed(2);
  byId("stat-depth").textContent = `${stats.depth} / ${stats.maxDepth} 层`;
  byId("stat-likes").textContent = stats.likes;
}

function tree(children, parent, matches) {
  const grouping = el("ol", undefined, parent ? "replies" : "");
  for (const comment of children.get(parent) ?? []) {
    const item = el("li");
    item.id = `comment-${comment.id}`;
    const article = el("article", undefined, "node");
    article.tabIndex = -1;
    article.setAttribute("aria-label", `#${comment.id} ${comment.author}的评论`);
    const avatar = el("span", Array.from(comment.author)[0], "avatar");
    avatar.setAttribute("aria-hidden", "true");
    const contents = el("div");
    const header = el("header");
    const date = new Date(comment.created * 1000);
    const time = el("time", timeFormat.format(date));
    time.dateTime = date.toISOString();
    header.append(el("strong", comment.author), time, el("span", `#${comment.id}`, "ref"));
    if (pinned === comment.id) header.append(el("span", "置顶", "pinned"));
    if (matches && !matches.has(comment.id)) header.append(el("span", "上文", "context-label"));
    const actions = el("div", undefined, "node-actions");
    actions.append(action(`赞 ${comment.likes}`, "like", comment.id));
    if (comment.depth < 3) actions.append(action("回复", "reply", comment.id));
    else actions.append(el("span", "已达第 3 层", "depth-limit"));
    if (comment.replies && !matches) {
      const hidden = collapsed.has(comment.id);
      const toggle = action(hidden ? `展开回复（${comment.replies}）` : "收起回复", "toggle", comment.id);
      toggle.setAttribute("aria-expanded", String(!hidden));
      toggle.setAttribute("aria-controls", `replies-${comment.id}`);
      actions.append(toggle);
    }
    if (!comment.parent) {
      actions.append(action(pinned === comment.id ? "取消置顶" : "置顶",
                            pinned === comment.id ? "unpin" : "pin", comment.id));
    }
    actions.append(action("删除", "delete", comment.id, "remove"));
    contents.append(header, el("p", comment.text), actions);
    article.append(avatar, contents);
    item.append(article);
    if (children.has(comment.id)) {
      const replies = tree(children, comment.id, matches);
      replies.id = `replies-${comment.id}`;
      replies.hidden = !matches && collapsed.has(comment.id);
      item.append(replies);
    }
    grouping.append(item);
  }
  return grouping;
}

function renderArchive() {
  const items = el("ol");
  for (const entry of archived) {
    const {comment, archivedAt, canRestore} = entry;
    const item = el("li", undefined, "archive-item");
    item.id = `archive-${comment.id}`;
    const title = el("strong", `#${comment.id}  ${comment.author}`);
    const footer = el("footer");
    const parent = comment.parent ? `原回复 #${comment.parent}` : "主评论";
    footer.append(el("span", `${parent} · 共 ${comment.replies + 1} 条 · ${timeFormat.format(new Date(archivedAt * 1000))}`, "archive-summary"));
    if (canRestore) footer.append(action("恢复分支", "restore", comment.id));
    else footer.append(el("span", "需先恢复上级评论", "archive-summary"));
    item.append(title, el("p", comment.text), footer);
    items.append(item);
  }
  list.replaceChildren(archived.length ? items : el("p", "回收站为空。移除的评论分支会显示在这里。", "empty"));
}

function render() {
  if (trashOpen) { renderArchive(); return; }
  const active = document.activeElement;
  const focus = list.contains(active) ? {...active.dataset} : {};
  const query = search.value.trim().toLocaleLowerCase();
  const filtering = query.length > 0;
  const visible = new Set();
  const matches = filtering ? new Set() : null;
  if (filtering) {
    // The engine sends parents before descendants. A reverse pass sends
    // matches back up the branch so deep replies retain their context.
    for (let i = comments.length - 1; i >= 0; --i) {
      const node = comments[i];
      const match = /^#\d+$/.test(query) ? `#${node.id}` === query
        : node.author.toLocaleLowerCase().includes(query) || node.text.toLocaleLowerCase().includes(query);
      if (match) matches.add(node.id);
      if (match || visible.has(node.id)) {
        visible.add(node.id);
        if (node.parent) visible.add(node.parent);
      }
    }
  }
  const summary = byId("filter-summary");
  summary.textContent = filtering ? `找到 ${matches.size} 条评论` : "";
  const children = new Map();
  for (const node of comments) {
    if (filtering && !visible.has(node.id)) continue;
    if (!children.has(node.parent)) children.set(node.parent, []);
    children.get(node.parent).push(node);
  }
  if (children.size) list.replaceChildren(tree(children, 0, matches));
  else list.replaceChildren(el("p", filtering ? "没有符合条件的评论。" : "还没有评论。可以先写一条。", "empty"));
  if (focus.action) {
    list.querySelector(`button[data-action="${focus.action}"][data-id="${focus.id}"]`)?.focus({preventScroll: true});
  }
}

async function request(url, init) {
  const response = await fetch(url, init);
  const payload = await response.json();
  if (!response.ok) throw new Error(payload.error || "请求失败。");
  return payload;
}

function topicURL(path, parameters = {}) {
  const query = new URLSearchParams({...parameters, topic});
  return `${path}?${query}`;
}

function setView(open) {
  trashOpen = open;
  byId("discussion-label").textContent = open ? "回收站" : "全部评论";
  trashToggle.textContent = open ? "返回评论" : "回收站";
  trashToggle.setAttribute("aria-pressed", String(open));
  byId("search-area").hidden = open;
  byId("sort-options").hidden = open;
  form.hidden = open;
  byId("total").textContent = "";
  byId("filter-summary").textContent = "";
  list.replaceChildren(el("p", "正在读取…", "empty"));
}

function useTopic(id) {
  const selected = topics.get(id);
  if (!selected) return;
  drafts.set(topic, {text: body.value, parent: replyTo?.id ?? replyAfterLoad});
  collapseByTopic.set(topic, collapsed);
  topic = id;
  collapsed = collapseByTopic.get(id) ?? new Set();
  comments = [];
  archived = [];
  pinned = 0;
  setReply(null);
  const draft = drafts.get(topic);
  body.value = draft?.text || "";
  replyAfterLoad = draft?.parent || 0;
  countBody();
  search.value = "";
  for (const value of document.querySelectorAll("#stats-panel dd")) value.textContent = "—";
  byId("topic-title").textContent = selected.title;
  byId("topic-summary").textContent = selected.summary;
  const route = byId("topic-route");
  route.setAttribute("aria-label", `讨论场景：${selected.stops.join("、")}`);
  route.replaceChildren(...selected.stops.map((stop) => el("span", stop)));
  document.title = `评论树 · ${selected.title}`;
  const url = new URL(location.href);
  url.searchParams.set("topic", topic);
  history.replaceState(null, "", url);
  setView(false);
  message("");
}

async function refresh() {
  const version = ++loadingVersion;
  list.setAttribute("aria-busy", "true");
  try {
    const path = trashOpen ? topicURL("/api/trash") : topicURL("/api/comments", {order});
    const data = await request(path);
    if (version !== loadingVersion) return;
    if (trashOpen) archived = data.items;
    else {
      comments = data.comments;
      pinned = data.pinned;
      if (replyAfterLoad) {
        setReply(comments.find((node) => node.id === replyAfterLoad) ?? null);
        replyAfterLoad = 0;
      }
      if (replyTo && !comments.some((node) => node.id === replyTo.id)) setReply(null);
    }
    renderStats(data.stats);
    render();
  } catch (error) {
    if (version !== loadingVersion) return;
    message(error.message, true);
    if (trashOpen || !comments.length) list.replaceChildren(el("p", "读取失败，请点刷新重试。", "empty"));
    throw error;
  } finally {
    if (version === loadingVersion) list.setAttribute("aria-busy", "false");
  }
}

async function mutate(url, init, success, afterRefresh) {
  if (mutating) return;
  mutating = true;
  byId("submit").disabled = true;
  topicSelect.disabled = true;
  trashToggle.disabled = true;
  try {
    const result = await request(topicURL(url), init);
    await success(result);
    // The write has committed. Report a subsequent refresh failure
    // separately so the user does not submit the same text twice.
    await refresh();
    afterRefresh?.();
  } catch (error) {
    message(error.message, true);
  } finally {
    mutating = false;
    byId("submit").disabled = false;
    topicSelect.disabled = !topics.size;
    trashToggle.disabled = false;
  }
}

function countBody() {
  byId("body-count").textContent = `${Array.from(body.value).length} / 400`;
}

body.addEventListener("input", countBody);
search.addEventListener("input", render);
topicSelect.addEventListener("change", () => {
  if (mutating) return;
  useTopic(topicSelect.value);
  refresh().catch(() => {});
});
trashToggle.addEventListener("click", () => {
  if (mutating) return;
  setView(!trashOpen);
  message("");
  refresh().catch(() => {});
});
byId("cancel-reply").addEventListener("click", () => { setReply(null); body.focus(); });
byId("refresh").addEventListener("click", async () => {
  try { await refresh(); message("已刷新。"); } catch { /* refresh announces the error */ }
});

for (const button of sortButtons) {
  button.addEventListener("click", () => {
    if (mutating) return;
    order = button.dataset.order;
    for (const item of sortButtons) item.setAttribute("aria-pressed", String(item === button));
    refresh().catch(() => {});
  });
}

form.addEventListener("submit", (event) => {
  event.preventDefault();
  const name = author.value.trim();
  const text = body.value.replace(/[\r\n\t]+/g, " ").trim();
  if (!name || Array.from(name).length > 32) { message("请输入 1 到 32 字的昵称。", true); author.focus(); return; }
  if (!text || Array.from(text).length > 400) { message("请输入 1 到 400 字的评论。", true); body.focus(); return; }
  const parent = replyTo?.id ?? 0;
  mutate("/api/comments", {
    method: "POST",
    headers: {"Content-Type": "application/json"},
    body: JSON.stringify({author: name, text, parent}),
  }, ({id}) => {
    body.value = "";
    countBody();
    setReply(null);
    if (parent) {
      let current = comments.find((node) => node.id === parent);
      while (current) {
        collapsed.delete(current.id);
        current = comments.find((node) => node.id === current.parent);
      }
    }
    message(`已发布 #${id}。`);
  });
});

list.addEventListener("click", (event) => {
  const button = event.target.closest("[data-action]");
  if (!button || mutating) return;
  const id = Number(button.dataset.id);
  if (button.dataset.action === "restore") {
    mutate(`/api/comments/${id}/restore`, {method: "POST"},
           ({restored}) => message(`已恢复 ${restored} 条评论。`),
           () => (list.querySelector("button") || byId("discussion-heading")).focus());
    return;
  }
  const node = comments.find((item) => item.id === id);
  if (!node) return;
  switch (button.dataset.action) {
    case "reply":
      setReply(node);
      body.focus();
      break;
    case "like":
      mutate(`/api/comments/${id}/like`, {method: "POST"}, () => message(`已为 #${id} 点赞。`));
      break;
    case "pin":
    case "unpin":
      mutate(`/api/comments/${id}/${button.dataset.action}`, {method: "POST"},
             ({pinned: next}) => message(next ? `已置顶 #${next}。` : "已取消置顶。"), () => {
               const control = byId(`comment-${id}`)?.querySelector("[data-action=pin], [data-action=unpin]");
               control?.focus({preventScroll: true});
             });
      break;
    case "toggle":
      if (collapsed.has(id)) collapsed.delete(id);
      else collapsed.add(id);
      render();
      break;
    case "delete":
      deleting = id;
      dialog.returnValue = "cancel";
      byId("delete-detail").textContent = node.replies
        ? `#${id} 和下面的 ${node.replies} 条回复会一起移入回收站。` : `将 #${id} 移入回收站？`;
      dialog.showModal();
      break;
  }
});

dialog.addEventListener("close", () => {
  const id = deleting;
  deleting = null;
  if (dialog.returnValue === "delete" && id) {
    const node = comments.find((item) => item.id === id);
    const siblings = comments.filter((item) => item.parent === node?.parent);
    const index = siblings.findIndex((item) => item.id === id);
    const nearby = [siblings[index + 1]?.id, siblings[index - 1]?.id, node?.parent];
    mutate(`/api/comments/${id}`, {method: "DELETE"}, ({removed}) => {
      message(`已移入回收站 ${removed} 条评论。`);
    }, () => {
      const articles = nearby.map((candidate) => byId(`comment-${candidate}`)?.firstElementChild);
      const focus = articles.find((article) => article?.getClientRects().length) || byId("discussion-heading");
      focus.focus();
    });
  }
});

async function initialize() {
  try {
    const data = await request("/api/topics");
    for (const entry of data.topics) topics.set(entry.id, entry);
    topicSelect.replaceChildren(...data.topics.map((entry) => new Option(entry.title, entry.id)));
    const requested = new URL(location.href).searchParams.get("topic");
    topicSelect.value = topics.has(requested) ? requested : "ride";
    useTopic(topicSelect.value);
    topicSelect.disabled = false;
  } catch (error) {
    message("主题列表暂时无法读取，当前显示默认讨论。", true);
  }
  await refresh();
}

initialize().catch(() => {});
