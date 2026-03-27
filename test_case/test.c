#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// 模拟内核的链表结构
struct list_head {
    struct list_head *next, *prev;
};

// 模拟DRM模式结构体
struct drm_display_mode {
    struct list_head head; // 链表头
    int width;
    int height;
};

// 模拟DRM连接器结构体
struct drm_connector {
    // 我们不需要完整的dev和mutex，只在函数内部模拟检查
    struct list_head probed_modes; // 探测到的模式链表
};

// 模拟的模式列表
struct common_mode {
    int w;
    int h;
};

// 一些常见的显示模式
struct common_mode common_modes[] = {
    {1920, 1080},
    {1280, 720},
    {0, 0},     // 一个无效的模式，用来模拟创建失败
    {800, 600},
    {1024, 768},
};

// 链表初始化宏
#define INIT_LIST_HEAD(ptr) do { \
    (ptr)->next = (ptr); (ptr)->prev = (ptr); \
} while (0)

// 为了能在标准C中遍历链表，我们实现一个简单的 list_for_each 宏
#define list_for_each(pos, head) \
    for (pos = (head)->next; pos != (head); pos = pos->next)

// 链表添加函数
static inline void list_add_tail(struct list_head *new, struct list_head *head)
{
    struct list_head *prev = head->prev;
    new->next = head;
    new->prev = prev;
    prev->next = new;
    head->prev = new;
}

// 模拟 drm_mode_probed_add 函数
// 为了简化，我们移除了锁检查，只保留核心的链表操作
void drm_mode_probed_add(struct drm_connector *connector,
                         struct drm_display_mode *mode)
{
    // 将模式添加到 connector 的 probed_modes 链表尾部
    list_add_tail(&mode->head, &connector->probed_modes);
    printf("模式 %dx%d 已添加到链表\n", mode->width, mode->height);
}

// 模拟 drm_cvt_mode 函数
// 这个函数尝试创建一个模式，如果失败则返回 NULL
struct drm_display_mode *drm_cvt_mode(int w, int h)
{
    // 如果宽或高为0，模拟创建失败
    if (w <= 0 || h <= 0) {
        printf("创建模式 %dx%d 失败\n", w, h);
        return NULL;
    }

    // 模拟成功创建一个模式对象
    struct drm_display_mode *mode = (struct drm_display_mode*)malloc(sizeof(*mode));
    if (!mode) {
        perror("malloc failed");
        return NULL;
    }
    
    // 初始化模式的链表头和数据
    INIT_LIST_HEAD(&mode->head);
    mode->width = w;
    mode->height = h;

    printf("成功创建模式 %dx%d\n", w, h);
    return mode;
}

// 一个辅助函数，用于打印所有已探测到的模式
void print_probed_modes(struct drm_connector *connector)
{
    struct drm_display_mode *mode;
    
    printf("\n--- 已探测到的模式列表 ---\n");
    // 遍历链表
    struct list_head *pos;
    list_for_each(pos, &connector->probed_modes) {
        // 从链表头指针获取整个结构体的地址
        mode = (struct drm_display_mode*)((char*)pos - (unsigned long)(&((struct drm_display_mode*)0)->head));
        printf("%dx%d\n", mode->width, mode->height);
    }
    printf("--------------------------\n");
}

struct Person {
  int age;
  int height;
  int weight;
};

int test(struct common_mode* modes, int len) {
    struct drm_connector connector;
    int i;

    // 初始化连接器的模式链表
    INIT_LIST_HEAD(&connector.probed_modes);

    // 遍历 common_modes 数组
    for (i = 0; i < len; i++) {
        struct drm_display_mode *mode;

        // 尝试创建一个模式
        mode = drm_cvt_mode(modes[i].w, modes[i].h);

        // // 核心逻辑：检查模式是否创建成功
        // if (!mode)
        //     continue; // 如果失败，则跳过后续操作

        // 如果成功，则将模式添加到连接器的链表中
        drm_mode_probed_add(&connector, mode);
    }

	return 0;
}


