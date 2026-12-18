// SPDX-License-Identifier: GPL-2.0-only
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <linux/virtio_gpu.h>

#define cpu_to_le32(value) (value)
#define cpu_to_le64(value) (value)
#define gem_to_virtio_gpu_obj(object) (object)

enum {
	QUEUE_SIZE = 2, PAGE = 4096, WIDTH = 64, HEIGHT = 64,
	PIXEL_COUNT = WIDTH * HEIGHT, IMAGE_BYTES = PIXEL_COUNT * 4,
	COMMAND_CAPACITY = 1408,
};

struct virtio_gpu_object { uint32_t hw_res_handle; bool created; };
struct virtio_gpu_object_array { struct virtio_gpu_object *objs[1]; };
struct virtio_gpu_object_params {
	uint32_t format, width, height, target, bind, depth, array_size;
	uint32_t last_level, nr_samples, flags;
};
struct drm_virtgpu_3d_box { uint32_t x, y, z, w, h, d; };
struct virtio_gpu_fence { uint64_t id; };
struct virtio_gpu_vbuffer {
	uint32_t length, data_size;
	void *data_buf;
	struct virtio_gpu_object_array *objs;
};

struct descriptor { uint64_t address; uint32_t length; uint16_t flags, next; };
struct avail { uint16_t flags, index, ring[QUEUE_SIZE]; };
struct used_entry { uint32_t id, length; };
struct used { uint16_t flags, index; struct used_entry ring[QUEUE_SIZE]; };
struct control_page {
	struct descriptor descriptors[QUEUE_SIZE];
	struct avail available;
	struct used used;
	_Alignas(8) unsigned char command[COMMAND_CAPACITY];
	struct virtio_gpu_ctrl_hdr response;
};
_Static_assert(sizeof(struct control_page) <= PAGE, "control queue must fit in one DMA page");

struct virtio_gpu_device {
	volatile struct control_page *queue;
	volatile uint8_t *common;
	volatile uint16_t *notify;
	volatile uint32_t *pixels;
	uint16_t timer_port, seen;
	uint32_t status;
	bool ready;
	struct virtio_gpu_vbuffer request;
	_Alignas(8) unsigned char command[COMMAND_CAPACITY];
	struct virtio_gpu_fence fence;
};

static struct virtio_gpu_device gpu;
void *memset(void *, int, size_t);
int strscpy(char *, const char *, size_t);

static inline uint32_t in32(uint16_t port)
{
	uint32_t value;
	__asm__ volatile("inl %w1, %0" : "=a"(value) : "Nd"(port) : "memory");
	return value;
}
static inline void out32(uint16_t port, uint32_t value)
{
	__asm__ volatile("outl %0, %w1" :: "a"(value), "Nd"(port) : "memory");
}
static inline void fence_memory(void) { __asm__ volatile("mfence" ::: "memory"); }
static inline uint32_t ticks(void) { return in32(gpu.timer_port) & 0xffffff; }
static inline bool timed_out(uint32_t start)
{
	return ((ticks() - start) & 0xffffff) >= 7159090; /* two seconds */
}
static inline uint16_t read16(volatile uint8_t *p) { return *(volatile uint16_t *)p; }
static inline uint32_t read32(volatile uint8_t *p) { return *(volatile uint32_t *)p; }
static inline void write16(volatile uint8_t *p, uint16_t v) { *(volatile uint16_t *)p = v; }
static inline void write32(volatile uint8_t *p, uint32_t v) { *(volatile uint32_t *)p = v; }
static inline void write64(volatile uint8_t *p, uint64_t v)
{
	write32(p, (uint32_t)v);
	write32(p + 4, (uint32_t)(v >> 32));
}

static void *virtio_gpu_alloc_cmd(struct virtio_gpu_device *vgdev,
				  struct virtio_gpu_vbuffer **request, uint32_t size)
{
	vgdev->request = (struct virtio_gpu_vbuffer){ .length = size };
	*request = &vgdev->request;
	return vgdev->command;
}

static void virtio_gpu_queue_fenced_ctrl_buffer(struct virtio_gpu_device *vgdev,
					       struct virtio_gpu_vbuffer *request,
					       struct virtio_gpu_fence *fence)
{
	if (vgdev->status != VIRTIO_GPU_RESP_OK_NODATA)
		return;
	if (request->length > COMMAND_CAPACITY ||
	    request->data_size > COMMAND_CAPACITY - request->length) {
		vgdev->status = 0xff01;
		return;
	}
	if (!fence)
		fence = &vgdev->fence;
	++fence->id;
	struct virtio_gpu_ctrl_hdr *header = (void *)vgdev->command;
	header->flags |= VIRTIO_GPU_FLAG_FENCE;
	header->fence_id = fence->id;

	volatile struct control_page *queue = vgdev->queue;
	for (uint32_t i = 0; i < request->length; ++i)
		queue->command[i] = vgdev->command[i];
	const uint8_t *data = request->data_buf;
	for (uint32_t i = 0; i < request->data_size; ++i)
		queue->command[request->length + i] = data[i];

	queue->response.type = 0;
	queue->descriptors[0] = (struct descriptor){
		.address = (uintptr_t)queue->command,
		.length = request->length + request->data_size, .flags = 1, .next = 1,
	};
	queue->descriptors[1] = (struct descriptor){
		.address = (uintptr_t)&queue->response,
		.length = sizeof(queue->response), .flags = 2,
	};
	uint16_t index = queue->available.index;
	queue->available.ring[index % QUEUE_SIZE] = 0;
	fence_memory();
	queue->available.index = index + 1;
	fence_memory();
	*vgdev->notify = 0;

	uint32_t start = ticks();
	while (queue->used.index == vgdev->seen) {
		if (timed_out(start)) {
			vgdev->status = 0xff02;
			return;
		}
		__asm__ volatile("pause");
	}
	fence_memory();
	struct used_entry entry = queue->used.ring[vgdev->seen % QUEUE_SIZE];
	++vgdev->seen;
	vgdev->status = queue->response.type;
	if (entry.id || entry.length < sizeof(queue->response) ||
	    !(queue->response.flags & VIRTIO_GPU_FLAG_FENCE) ||
	    queue->response.fence_id != fence->id)
		vgdev->status = 0xff03;
}

static void virtio_gpu_queue_ctrl_buffer(struct virtio_gpu_device *vgdev,
					 struct virtio_gpu_vbuffer *request)
{
	virtio_gpu_queue_fenced_ctrl_buffer(vgdev, request, NULL);
}

#include "linux_commands.inc"

static uint32_t config_read(uint32_t function, unsigned offset)
{
	out32(0xcf8, function | offset);
	return in32(0xcfc);
}
static uint64_t bar_address(uint32_t function, unsigned bar)
{
	if (bar > 5)
		return 0;
	unsigned offset = 0x10 + bar * 4;
	uint32_t low = config_read(function, offset);
	if ((low & 7) == 0)
		return low & ~15u;
	if ((low & 7) == 4 && bar < 5)
		return (uint64_t)config_read(function, offset + 4) << 32 | (low & ~15u);
	return 0;
}

static bool configure_transport(uint32_t function)
{
	uint64_t common = 0, notify = 0;
	uint32_t multiplier = 0, notify_size = 0;
	if (!(config_read(function, 4) & 0x00100000))
		return false;
	unsigned offset = config_read(function, 0x34) & 0xfc;
	for (unsigned count = 0; count < 48 && offset >= 0x40; ++count) {
		uint32_t header = config_read(function, offset);
		uint32_t length = (header >> 16) & 0xff;
		uint32_t kind = header >> 24;
		if ((header & 0xff) == 9 && length >= 16 && offset + length <= 256) {
			uint64_t bar = bar_address(function, config_read(function, offset + 4) & 0xff);
			uint32_t first = config_read(function, offset + 8);
			uint32_t extent = config_read(function, offset + 12);
			if (bar && bar <= UINT64_MAX - first) {
				if (kind == 1 && !common && extent >= 56 && !(first & 3))
					common = bar + first;
				if (kind == 2 && !notify && length >= 20 && extent >= 2) {
					notify = bar + first;
					notify_size = extent;
					multiplier = config_read(function, offset + 16);
				}
			}
		}
		offset = (header >> 8) & 0xfc;
	}
	if (!common || !notify)
		return false;
	uint32_t command = config_read(function, 4) & 0xffff;
	out32(0xcf8, function | 4);
	out32(0xcfc, command | 0x406); /* memory, bus mastering, polling */
	volatile uint8_t *c = (void *)(uintptr_t)common;
	gpu.common = c;
	c[20] = 0;
	uint32_t start = ticks();
	while (c[20] != 0)
		if (timed_out(start))
			return false;
	c[20] = 1;
	c[20] = 3;
	write32(c, 0);
	bool virgl = read32(c + 4) & (1u << VIRTIO_GPU_F_VIRGL);
	write32(c, 1);
	if (!virgl || !(read32(c + 4) & 1))
		return false;
	write32(c + 8, 0);
	write32(c + 12, 1u << VIRTIO_GPU_F_VIRGL);
	write32(c + 8, 1);
	write32(c + 12, 1); /* VIRTIO_F_VERSION_1 */
	c[20] = 11;
	if (!(c[20] & 8) || !read16(c + 18))
		return false;
	write16(c + 22, 0);
	if (read16(c + 24) < QUEUE_SIZE || read16(c + 28))
		return false;
	uint64_t doorbell = (uint64_t)read16(c + 30) * multiplier;
	if (doorbell + 2 > notify_size || notify > UINT64_MAX - doorbell || ((notify + doorbell) & 1))
		return false;
	gpu.notify = (void *)(uintptr_t)(notify + doorbell);
	gpu.queue->available.flags = 1;
	write16(c + 24, QUEUE_SIZE);
	write16(c + 26, 0xffff);
	write64(c + 32, (uintptr_t)gpu.queue->descriptors);
	write64(c + 40, (uintptr_t)&gpu.queue->available);
	write64(c + 48, (uintptr_t)&gpu.queue->used);
	write16(c + 28, 1);
	c[20] = 15;
	return true;
}

/* Wire values from the VirGL protocol (virgl_protocol.h and virgl_hw.h). */
enum {
	PIPE_TEXTURE_2D = 2, VIRGL_FORMAT_BGRA8 = 1, VIRGL_BIND_RENDER_TARGET = 2,
	VIRGL_CREATE_OBJECT = 1, VIRGL_OBJECT_SURFACE = 8,
	VIRGL_SET_FRAMEBUFFER_STATE = 5, VIRGL_CLEAR = 7, PIPE_CLEAR_COLOR0 = 4,
	CONTEXT = 1, RESOURCE = 1, SURFACE = 1,
};
#define VIRGL_CMD(command, object, words) ((command) | ((object) << 8) | ((words) << 16))

static struct virtio_gpu_object target = { .hw_res_handle = RESOURCE };
static struct virtio_gpu_object_array targets = { .objs = { &target } };

uint32_t coil_linux_virgl_open(uint32_t bus, uint32_t slot, uint32_t function,
			      uint64_t physical, uint16_t timer_port)
{
	if (!timer_port || !physical || (physical & (PAGE - 1)) || gpu.queue)
		return 0xff04;
	gpu.timer_port = timer_port;
	gpu.queue = (void *)(uintptr_t)physical;
	gpu.pixels = (void *)(uintptr_t)(physical + PAGE);
	memset((void *)gpu.queue, 0, PAGE);
	uint32_t address = 0x80000000u | bus << 16 | slot << 11 | function << 8;
	if (config_read(address, 0) != 0x10501af4 || !configure_transport(address)) {
		if (gpu.common)
			gpu.common[20] = 0;
		return 0xff05;
	}

	gpu.status = VIRTIO_GPU_RESP_OK_NODATA;
	virtio_gpu_cmd_context_create(&gpu, CONTEXT, 0, 7, "Coil OS");
	struct virtio_gpu_object_params parameters = {
		.format = VIRGL_FORMAT_BGRA8, .target = PIPE_TEXTURE_2D, .bind = VIRGL_BIND_RENDER_TARGET,
		.width = WIDTH, .height = HEIGHT, .depth = 1, .array_size = 1,
	};
	virtio_gpu_cmd_resource_create_3d(&gpu, &target, &parameters, &targets, &gpu.fence);
	struct virtio_gpu_mem_entry memory = { .addr = physical + PAGE, .length = IMAGE_BYTES };
	virtio_gpu_cmd_resource_attach_backing(&gpu, RESOURCE, &memory, 1, &gpu.fence);
	virtio_gpu_cmd_context_attach_resource(&gpu, CONTEXT, &targets);
	uint32_t setup[] = {
		VIRGL_CMD(VIRGL_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5),
		SURFACE, RESOURCE, VIRGL_FORMAT_BGRA8, 0, 0,
		VIRGL_CMD(VIRGL_SET_FRAMEBUFFER_STATE, 0, 3), 1, 0, SURFACE,
	};
	virtio_gpu_cmd_submit(&gpu, setup, sizeof(setup), CONTEXT, &targets, &gpu.fence);
	gpu.ready = gpu.status == VIRTIO_GPU_RESP_OK_NODATA;
	return gpu.status;
}

uint32_t coil_linux_virgl_clear(uint32_t color)
{
	if (!gpu.ready || color > 1)
		return 0xff06;
	uint32_t expected = color ? 0xff00ff00 : 0xffff00ff;
	for (unsigned i = 0; i < PIXEL_COUNT; ++i)
		gpu.pixels[i] = 0xdeadbeef;
	fence_memory();
	uint32_t one = 0x3f800000; /* IEEE 754 float 1.0 */
	uint32_t red_blue = color ? 0 : one;
	uint32_t commands[] = {
		VIRGL_CMD(VIRGL_CLEAR, 0, 8), PIPE_CLEAR_COLOR0,
		red_blue, color ? one : 0, red_blue, one, 0, 0, 0,
	};
	virtio_gpu_cmd_submit(&gpu, commands, sizeof(commands), CONTEXT, &targets, &gpu.fence);
	struct drm_virtgpu_3d_box box = { .w = WIDTH, .h = HEIGHT, .d = 1 };
	virtio_gpu_cmd_transfer_from_host_3d(&gpu, CONTEXT, 0, 0, WIDTH * 4, IMAGE_BYTES,
					    &box, &targets, &gpu.fence);
	if (gpu.status != VIRTIO_GPU_RESP_OK_NODATA)
		return gpu.status;
	for (unsigned i = 0; i < PIXEL_COUNT; ++i)
		if (gpu.pixels[i] != expected)
			return 0xff07;
	return gpu.status;
}

uint32_t coil_linux_virgl_sample(void)
{
	return gpu.pixels ? gpu.pixels[0] : 0;
}

/* This stream exercises vertex fetch, two shaders, perspective division,
 * interpolated varyings, triangle rasterization, and fragment output. */
enum {
	VIRGL_BIND_OBJECT = 2, VIRGL_SET_VIEWPORT = 4, VIRGL_SET_VERTEX_BUFFERS = 6,
	VIRGL_DRAW_VBO = 8, VIRGL_INLINE_WRITE = 9, VIRGL_BIND_SHADER = 31,
	VIRGL_OBJECT_BLEND = 1, VIRGL_OBJECT_SHADER = 4, VIRGL_OBJECT_VERTEX_ELEMENTS = 5,
	VIRGL_FORMAT_FLOAT4 = 31, VIRGL_FORMAT_R8 = 64, VIRGL_BIND_VERTEX = 16,
	VERTEX_RESOURCE = 2, VERTEX_SHADER = 2, FRAGMENT_SHADER = 3, ELEMENTS = 4, BLEND = 5,
	PIPE_PRIM_TRIANGLES = 4, PIPE_SHADER_VERTEX = 0, PIPE_SHADER_FRAGMENT = 1,
};

static bool triangle_initialized;
static struct virtio_gpu_object vertex_buffer = { .hw_res_handle = VERTEX_RESOURCE };
static const float vertices[3][8] = {
	{ -0.75f, -0.75f, -0.5f, 1.0f, 1, 0, 0, 1 },
	{  0.75f, -0.75f,  0.0f, 1.0f, 0, 1, 0, 1 },
	{  0.00f,  1.50f,  1.0f, 2.0f, 0, 0, 1, 1 },
};

static uint32_t float_word(float value)
{
	union { float value; uint32_t word; } bits = { .value = value };
	return bits.word;
}

static void submit_shader(uint32_t handle, uint32_t type, const char *text, size_t length)
{
	uint32_t command[64] = {0};
	unsigned words = (unsigned)((length + 3) / 4);
	if (words + 6 > sizeof(command) / sizeof(command[0])) {
		gpu.status = 0xff01;
		return;
	}
	command[0] = VIRGL_CMD(VIRGL_CREATE_OBJECT, VIRGL_OBJECT_SHADER, words + 5);
	command[1] = handle;
	command[2] = type;
	command[3] = (uint32_t)length;
	command[4] = 300; /* token budget for the renderer's TGSI parser */
	command[5] = 0;   /* no stream output */
	unsigned char *bytes = (void *)&command[6];
	for (size_t i = 0; i < length; ++i)
		bytes[i] = (unsigned char)text[i];
	virtio_gpu_cmd_submit(&gpu, command, (words + 6) * 4, CONTEXT, &targets, &gpu.fence);
}

static void upload_vertices(const float (*points)[8], unsigned count,
			    struct virtio_gpu_object_array *buffers)
{
	static uint32_t upload[12 + 36 * 8];
	unsigned bytes = count * 8 * 4;
	upload[0] = VIRGL_CMD(VIRGL_INLINE_WRITE, 0, 11 + count * 8);
	upload[1] = VERTEX_RESOURCE;
	for (unsigned i = 2; i < 9; ++i)
		upload[i] = 0;
	upload[9] = bytes;
	upload[10] = upload[11] = 1;
	for (unsigned i = 0; i < count; ++i)
		for (unsigned j = 0; j < 8; ++j)
			upload[12 + i * 8 + j] = float_word(points[i][j]);
	virtio_gpu_cmd_submit(&gpu, upload, (12 + count * 8) * 4, CONTEXT, buffers, &gpu.fence);
}

static void initialize_triangle(void)
{
	static const char vertex_shader[] =
		"VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
		"0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[1]\n2: END\n";
	static const char fragment_shader[] =
		"FRAG\nDCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n"
		"0: MOV OUT[0], IN[0]\n1: END\n";
	struct virtio_gpu_object_params parameters = {
		.format = VIRGL_FORMAT_R8, .target = 0, .bind = VIRGL_BIND_VERTEX,
		.width = 36 * 8 * sizeof(float), .height = 1, .depth = 1, .array_size = 1,
	};
	struct virtio_gpu_object_array buffers = { .objs = { &vertex_buffer } };
	virtio_gpu_cmd_resource_create_3d(&gpu, &vertex_buffer, &parameters, &buffers, &gpu.fence);
	virtio_gpu_cmd_context_attach_resource(&gpu, CONTEXT, &buffers);
	upload_vertices(vertices, 3, &buffers);

	submit_shader(VERTEX_SHADER, PIPE_SHADER_VERTEX, vertex_shader, sizeof(vertex_shader));
	submit_shader(FRAGMENT_SHADER, PIPE_SHADER_FRAGMENT, fragment_shader, sizeof(fragment_shader));

	uint32_t full_color_mask = 15u << 27;
	uint32_t setup[] = {
		VIRGL_CMD(VIRGL_BIND_SHADER, 0, 2), VERTEX_SHADER, PIPE_SHADER_VERTEX,
		VIRGL_CMD(VIRGL_BIND_SHADER, 0, 2), FRAGMENT_SHADER, PIPE_SHADER_FRAGMENT,
		VIRGL_CMD(VIRGL_CREATE_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 9), ELEMENTS,
		0, 0, 0, VIRGL_FORMAT_FLOAT4, 16, 0, 0, VIRGL_FORMAT_FLOAT4,
		VIRGL_CMD(VIRGL_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1), ELEMENTS,
		VIRGL_CMD(VIRGL_SET_VERTEX_BUFFERS, 0, 3), 32, 0, VERTEX_RESOURCE,
		VIRGL_CMD(VIRGL_SET_VIEWPORT, 0, 7), 0,
		float_word(32), float_word(32), float_word(0.5f),
		float_word(32), float_word(32), float_word(0.5f),
		VIRGL_CMD(VIRGL_CREATE_OBJECT, VIRGL_OBJECT_BLEND, 11), BLEND, 0, 0,
		full_color_mask, full_color_mask, full_color_mask, full_color_mask,
		full_color_mask, full_color_mask, full_color_mask, full_color_mask,
		VIRGL_CMD(VIRGL_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1), BLEND,
	};
	virtio_gpu_cmd_submit(&gpu, setup, sizeof(setup), CONTEXT, &targets, &gpu.fence);
	triangle_initialized = gpu.status == VIRTIO_GPU_RESP_OK_NODATA;
}

static bool perspective_matches(unsigned x, unsigned y)
{
	/* Window-space vertices are (8,8), (56,8), and (32,56). Weights
	 * below are scaled by 192 at the pixel center, then corrected for
	 * the third vertex having clip-space W=2. */
	unsigned top = 2 * y + 1 - 16;
	unsigned green = 2 * (2 * x + 1 - 16) - top;
	unsigned red = 192 - green - 2 * top;
	unsigned total = 192 - top;
	unsigned weights[] = { top, green, red };
	uint32_t pixel = gpu.pixels[y * WIDTH + x];
	for (unsigned i = 0; i < 3; ++i) {
		int expected = (int)((weights[i] * 255 + total / 2) / total);
		int actual = (pixel >> (i * 8)) & 255;
		if (actual < expected - 2 || actual > expected + 2)
			return false;
	}
	return true;
}

static void draw_vertices(unsigned count)
{
	for (unsigned i = 0; i < PIXEL_COUNT; ++i)
		gpu.pixels[i] = 0xdeadbeef;
	fence_memory();
	uint32_t commands[] = {
		VIRGL_CMD(VIRGL_CLEAR, 0, 8), PIPE_CLEAR_COLOR0, 0, 0, 0, float_word(1), 0, 0, 0,
		VIRGL_CMD(VIRGL_DRAW_VBO, 0, 12), 0, count, PIPE_PRIM_TRIANGLES, 0, 1, 0, 0, 0, 0, 0, count - 1, 0,
	};
	virtio_gpu_cmd_submit(&gpu, commands, sizeof(commands), CONTEXT, &targets, &gpu.fence);
	struct drm_virtgpu_3d_box box = { .w = WIDTH, .h = HEIGHT, .d = 1 };
	virtio_gpu_cmd_transfer_from_host_3d(&gpu, CONTEXT, 0, 0, WIDTH * 4, IMAGE_BYTES,
					    &box, &targets, &gpu.fence);
}

uint32_t coil_linux_virgl_triangle(void)
{
	if (!gpu.ready)
		return 0xff06;
	if (!triangle_initialized)
		initialize_triangle();
	if (!triangle_initialized)
		return gpu.status;
	struct virtio_gpu_object_array buffers = { .objs = { &vertex_buffer } };
	upload_vertices(vertices, 3, &buffers);
	draw_vertices(3);
	if (gpu.status != VIRTIO_GPU_RESP_OK_NODATA)
		return gpu.status;
	unsigned covered = 0;
	for (unsigned i = 0; i < PIXEL_COUNT; ++i) {
		uint32_t pixel = gpu.pixels[i];
		if ((pixel >> 24) != 255)
			return 0xff08;
		covered += (pixel & 0xffffff) != 0;
	}
	/* The projected base and height are both 48 pixels. */
	if (covered < 1100 || covered > 1200 || gpu.pixels[0] != 0xff000000 ||
	    !perspective_matches(32, 32) || !perspective_matches(18, 18) ||
	    !perspective_matches(46, 18) || !perspective_matches(32, 47))
		return 0xff08;
	return gpu.status;
}

uint32_t coil_linux_virgl_pixel(uint32_t position)
{
	return gpu.pixels && position < PIXEL_COUNT ? gpu.pixels[position] : 0;
}

struct point { float x, y, z; };

static struct point rotate(struct point p, float sine, float cosine)
{
	float x = cosine * p.x + sine * p.z;
	float z = cosine * p.z - sine * p.x;
	/* A fixed camera tilt keeps the top face visible. */
	return (struct point){ x, 0.8660254f * p.y - 0.5f * z, 0.5f * p.y + 0.8660254f * z };
}

uint32_t coil_linux_virgl_cube(void)
{
	if (!gpu.ready)
		return 0xff06;
	if (!triangle_initialized)
		initialize_triangle();
	if (!triangle_initialized)
		return gpu.status;

	static const struct point corners[] = {
		{-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1},
		{-1,-1,1}, {1,-1,1}, {1,1,1}, {-1,1,1},
	};
	static const unsigned faces[6][4] = {
		{0,3,2,1}, {4,5,6,7}, {0,4,7,3},
		{1,2,6,5}, {0,1,5,4}, {3,7,6,2},
	};
	static const struct point normals[] = {
		{0,0,-1}, {0,0,1}, {-1,0,0}, {1,0,0}, {0,-1,0}, {0,1,0},
	};
	static const float colors[6][3] = {
		{0.28f,0.91f,0.77f}, {0.93f,0.46f,0.37f}, {0.60f,0.49f,1.00f},
		{0.32f,0.61f,1.00f}, {0.84f,0.39f,0.71f}, {1.00f,0.83f,0.40f},
	};
	static const unsigned indices[] = {0,1,2,0,2,3};
	static float sine = 0.3826834f, cosine = 0.9238795f;
	static unsigned frame;
	static float points[36][8];
	unsigned count = 0;

	for (unsigned face = 0; face < 6; ++face) {
		struct point normal = rotate(normals[face], sine, cosine);
		/* Faces are one unit from the center. Camera is at z=-4.2.
		 * A convex cube's front-facing polygons have disjoint interiors. */
		if (-4.2f * normal.z <= 1.0f)
			continue;
		float light = 0.62f - 0.28f * normal.z + 0.10f * normal.y;
		for (unsigned i = 0; i < 6; ++i) {
			struct point p = rotate(corners[faces[face][indices[i]]], sine, cosine);
			float w = p.z + 4.2f;
			float *out = points[count++];
			out[0] = 2.15f * p.x;
			out[1] = 2.15f * p.y;
			out[2] = w - 1.0f;
			out[3] = w;
			for (unsigned channel = 0; channel < 3; ++channel)
				out[channel + 4] = colors[face][channel] * light;
			out[7] = 1.0f;
		}
	}
	struct virtio_gpu_object_array buffers = { .objs = { &vertex_buffer } };
	upload_vertices(points, count, &buffers);
	draw_vertices(count);
	if (gpu.status != VIRTIO_GPU_RESP_OK_NODATA)
		return gpu.status;
	unsigned covered = 0;
	for (unsigned i = 0; i < PIXEL_COUNT; ++i) {
		if ((gpu.pixels[i] >> 24) != 255)
			return 0xff09;
		covered += (gpu.pixels[i] & 0xffffff) != 0;
	}
	if (covered < 500 || covered >= PIXEL_COUNT || gpu.pixels[0] != 0xff000000)
		return 0xff09;

	float next_sine = sine * 0.9980267f + cosine * 0.0627905f;
	cosine = cosine * 0.9980267f - sine * 0.0627905f;
	sine = next_sine;
	if (++frame == 100) {
		frame = 0;
		sine = 0.3826834f;
		cosine = 0.9238795f;
	}
	return gpu.status;
}
