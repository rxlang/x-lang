import class app.*

# v-if / v-for / v-bind 动态绑定多个值
def make():
    show = ref(True)
    items = ref(["a", "b"])
    attrs = ref({"class": "box", "data-kind": "demo"})
    return {"show": show, "items": items, "attrs": attrs}

app = create_app({
    "setup": make,
    "template": "<div>" +
                "<p v-if='show.value'>visible</p>" +
                "<li v-for='it in items.value'>{{ it }}</li>" +
                "<span v-bind='attrs.value'>bind</span>" +
                "</div>",
})
tree = app.mount("#")
h = app.html
assert "visible" in h and "box" in h and "demo" in h, h
assert h.count("<li") == 2 and "a" in h and "b" in h, h

# v-if 切换（响应式）
def find_p(node):
    if node.tag == "p":
        return node
    for c in node.children:
        r = find_p(c)
        if r is not None:
            return r
    return None

# 通过 setup 返回的 ref 不可直接拿 → 用响应式更新触发：这里经由事件绕行
btn2 = None
# 直接构造第二个 app 验证 v-if 响应式切换
def make2():
    show = ref(True)
    def toggle():
        show.value = not show.value
    return {"show": show, "toggle": toggle}
app2 = create_app({
    "setup": make2,
    "template": "<div><button @click='toggle()'>t</button><p v-if='show.value'>visible</p></div>",
})
t2 = app2.mount("#")
assert "visible" in app2.html
def find_tag(node, tag):
    if not isinstance(node, VNode):
        return None
    if node.tag == tag:
        return node
    for c in node.children:
        r = find_tag(c, tag)
        if r is not None:
            return r
    return None

find_tag(t2, "button").fire("click")
assert "visible" not in app2.html, app2.html
find_tag(t2, "button").fire("click")
assert "visible" in app2.html, app2.html

# 组件 + defineModel 双向绑定
def make_child():
    model = define_model("")
    return {"model": model}
child_tpl = "<input v-model='model' /><span>{{ model.value }}</span>"
parent_state = ref("start")
def make_parent():
    return {"title": parent_state}
app3 = create_app({
    "setup": make_parent,
    "components": {"MyInput": {"setup": make_child, "template": child_tpl}},
    "template": "<div><MyInput v-model='title' /></div>",
})
app3.mount("#")
assert "start" in app3.html, app3.html
# 找到子组件的 input，fire input → 子 model → 父 title
def find_input(node):
    if node.tag == "input":
        return node
    for c in node.children:
        r = find_input(c)
        if r is not None:
            return r
    return None
inp3 = find_input(app3.tree)
inp3.fire("input", "changed")
assert "changed" in app3.html, app3.html

# watch_effect 的 stop() 取消订阅
ticks = ref(0)
seen_ticks = []
stop = watch_effect(lambda: seen_ticks.append(ticks.value))
ticks.value = 1
stop()
ticks.value = 2
assert seen_ticks == [0, 1], str(seen_ticks)
print("VUE_FULL PASSED")
