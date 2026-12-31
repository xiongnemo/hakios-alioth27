/* UEFI only, never run a firmware timer while a child owns the display.
 * One relative event. Restart on successful reads, not on retry attempts.
 * The handler has no device or storage work, just one console line. */
static void *pick_event;
static volatile int pick_late;

static void EFIAPI
pick_timeout(void *event, void *ctx)
{
	if (!pick_event || event != pick_event || pick_late) return;
	pick_late = 1;
	if (ST->con_out && ST->con_out->output_string)
		ST->con_out->output_string(ST->con_out, (const char16 *)u"\r\nBoot paused: no progress for 10 seconds.\r\n");
}

static void
pick_unwatch(void)
{
	void *event = pick_event;
	pick_event = NULL;
	if (event) BS->close_event(event);
}

static void
pick_progress(void)
{
	efi_status (EFIAPI *schedule)(void *, int, uint64_t) = BS->set_timer;
	if (pick_event && !pick_late && EFI_ERROR(schedule(pick_event, 2, 100000000ULL)))
		pick_unwatch();
}

static int
pick_watch(void)
{
	efi_status (EFIAPI *create)(uint32_t, uint64_t, void (EFIAPI *)(void *, void *), void *, void **) = BS->create_event;
	void *event = NULL;
	if (!create || !BS->set_timer || !BS->close_event ||
	    EFI_ERROR(create(0x80000200u, 8, pick_timeout, NULL, &event))) return 0;
	pick_event = event;
	pick_late = 0;
	pick_progress();
	return pick_event != NULL;
}
#define PICK_PROGRESS() pick_progress()
