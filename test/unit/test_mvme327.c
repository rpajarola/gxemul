/*
 *  Unit tests for the Motorola MVME327A VMEbus SCSI IPC Controller
 *  (src/devices/dev_mvme327.c).
 */

#include <string.h>

#include "dev_mvme327.h"
#include "diskimage.h"
#include "memory.h"
#include "unit.h"

#define	TEST_RAM_SIZE	0x10000

struct mock_mvme327_env {
	uint8_t		ram[TEST_RAM_SIZE];
	int		irq_asserted[8];
	int		irq_events;
	uint8_t		target_present[8];
	int		scsi_calls;
	uint8_t		last_cdb[16];
	size_t		last_cdb_len;
	uint8_t		written_data[256];
	size_t		written_len;
	int		exec_order[8];
	int		exec_order_len;
	uint8_t		next_status;
	uint8_t		next_msg_in;
};

static void put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t) (v >> 8);
	p[1] = (uint8_t) v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t) (v >> 24);
	p[1] = (uint8_t) (v >> 16);
	p[2] = (uint8_t) (v >> 8);
	p[3] = (uint8_t) v;
}

static uint16_t get_be16(const uint8_t *p)
{
	return (uint16_t) (((uint16_t) p[0] << 8) | p[1]);
}

static uint32_t get_be32(const uint8_t *p)
{
	return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
	    ((uint32_t) p[2] << 8) | p[3];
}

static void mock_vme_irq(void *extra, int level, int asserted)
{
	struct mock_mvme327_env *e = (struct mock_mvme327_env *) extra;
	if (level >= 1 && level <= 7)
		e->irq_asserted[level] = asserted;
	e->irq_events++;
}

static int mock_dma_rw(void *extra, uint32_t paddr, uint8_t *buf,
	size_t len, int writeflag)
{
	struct mock_mvme327_env *e = (struct mock_mvme327_env *) extra;
	if (paddr + len > TEST_RAM_SIZE)
		return 0;
	if (writeflag == MEM_READ)
		memcpy(buf, e->ram + paddr, len);
	else
		memcpy(e->ram + paddr, buf, len);
	return 1;
}

static int mock_scsi_exist(void *extra, int target)
{
	struct mock_mvme327_env *e = (struct mock_mvme327_env *) extra;
	return (target >= 0 && target < 8) ? e->target_present[target] : 0;
}

static int mock_scsi_cmd(void *extra, int target, struct scsi_transfer *xfer)
{
	struct mock_mvme327_env *e = (struct mock_mvme327_env *) extra;
	uint8_t op = xfer->cmd_len > 0 ? xfer->cmd[0] : 0;

	e->scsi_calls++;
	e->last_cdb_len = xfer->cmd_len;
	if (xfer->cmd_len > 0 && xfer->cmd_len <= sizeof(e->last_cdb))
		memcpy(e->last_cdb, xfer->cmd, xfer->cmd_len);

	if (e->exec_order_len < 8)
		e->exec_order[e->exec_order_len++] = target;

	if (op == SCSICMD_INQUIRY) {
		static const uint8_t inq[36] = {
			0x00, 0x00, 0x02, 0x02, 31, 0, 0, 0,
			'T', 'E', 'S', 'T', ' ', ' ', ' ', ' ',
			'M', 'V', 'M', 'E', '3', '2', '7', ' ',
			'D', 'I', 'S', 'K', ' ', ' ', ' ', ' ',
			'1', '.', '0', ' '
		};
		scsi_transfer_allocbuf(&xfer->data_in_len, &xfer->data_in,
		    sizeof(inq), 0);
		memcpy(xfer->data_in, inq, sizeof(inq));
		scsi_transfer_allocbuf(&xfer->status_len, &xfer->status, 1, 0);
		xfer->status[0] = e->next_status;
		return 1;
	}

	if (op == SCSICMD_READ || op == SCSICMD_READ_10) {
		size_t n = (op == SCSICMD_READ_10) ?
		    (size_t) get_be16(xfer->cmd + 7) * 512U : 16;
		size_t i;
		scsi_transfer_allocbuf(&xfer->data_in_len, &xfer->data_in,
		    n, 0);
		for (i = 0; i < n; i++)
			xfer->data_in[i] = (uint8_t) (0xa0 + (i & 0x3f));
		scsi_transfer_allocbuf(&xfer->status_len, &xfer->status, 1, 0);
		xfer->status[0] = e->next_status;
		if (e->next_msg_in != 0) {
			scsi_transfer_allocbuf(&xfer->msg_in_len,
			    &xfer->msg_in, 1, 0);
			xfer->msg_in[0] = e->next_msg_in;
		}
		return 1;
	}

	if (op == SCSICMD_WRITE || op == SCSICMD_WRITE_10) {
		size_t n = (op == SCSICMD_WRITE_10) ?
		    (size_t) get_be16(xfer->cmd + 7) * 512U : 16;
		if (xfer->data_out == NULL) {
			scsi_transfer_allocbuf(&xfer->data_out_len,
			    &xfer->data_out, n, 0);
			return 2;
		}
		e->written_len = xfer->data_out_offset;
		if (e->written_len > sizeof(e->written_data))
			e->written_len = sizeof(e->written_data);
		memcpy(e->written_data, xfer->data_out, e->written_len);
		scsi_transfer_allocbuf(&xfer->status_len, &xfer->status, 1, 0);
		xfer->status[0] = e->next_status;
		return 1;
	}

	scsi_transfer_allocbuf(&xfer->status_len, &xfer->status, 1, 0);
	xfer->status[0] = e->next_status;
	return 1;
}

static uint8_t csr_r8(struct mvme327_data *d, uint32_t off)
{
	uint8_t v = 0;
	CHECK_EQ(dev_mvme327_csr_access(NULL, NULL, off, &v, 1, MEM_READ, d),
	    1);
	return v;
}

static uint16_t csr_r16(struct mvme327_data *d, uint32_t off)
{
	uint8_t buf[2] = { 0, 0 };
	CHECK_EQ(dev_mvme327_csr_access(NULL, NULL, off, buf, 2, MEM_READ, d),
	    1);
	return get_be16(buf);
}

static uint32_t csr_r32(struct mvme327_data *d, uint32_t off)
{
	uint8_t buf[4] = { 0, 0, 0, 0 };
	CHECK_EQ(dev_mvme327_csr_access(NULL, NULL, off, buf, 4, MEM_READ, d),
	    1);
	return get_be32(buf);
}

static void csr_w8(struct mvme327_data *d, uint32_t off, uint8_t v)
{
	CHECK_EQ(dev_mvme327_csr_access(NULL, NULL, off, &v, 1, MEM_WRITE, d),
	    1);
}

static void csr_w16(struct mvme327_data *d, uint32_t off, uint16_t v)
{
	uint8_t buf[2];
	put_be16(buf, v);
	CHECK_EQ(dev_mvme327_csr_access(NULL, NULL, off, buf, 2, MEM_WRITE, d),
	    1);
}

static void csr_w32(struct mvme327_data *d, uint32_t off, uint32_t v)
{
	uint8_t buf[4];
	put_be32(buf, v);
	CHECK_EQ(dev_mvme327_csr_access(NULL, NULL, off, buf, 4, MEM_WRITE, d),
	    1);
}

static struct mvme327_data *make_dev(struct mock_mvme327_env *env)
{
	struct mvme327_callbacks cb;
	memset(env, 0, sizeof(*env));
	env->target_present[0] = 1;
	env->target_present[2] = 1;
	memset(&cb, 0, sizeof(cb));
	cb.extra = env;
	cb.vme_irq_cb = mock_vme_irq;
	cb.dma_rw = mock_dma_rw;
	cb.scsi_exist = mock_scsi_exist;
	cb.scsi_cmd = mock_scsi_cmd;
	return dev_mvme327_create(NULL, MVME327_DEFAULT_HOST_ID, &cb);
}

/*  Helper: create a BPP channel at ch_pa with 1 cmd sentinel and 1 status sentinel.  */
static uint8_t create_channel(struct mvme327_data *d,
	struct mock_mvme327_env *env, uint32_t ch_pa, uint32_t cmd_null,
	uint32_t sts_null, uint8_t ipl, uint8_t ivec, uint8_t prio)
{
	uint8_t status;

	memset(env->ram + ch_pa, 0, 24);
	memset(env->ram + cmd_null, 0, 12);
	memset(env->ram + sts_null, 0, 12);
	put_be32(env->ram + ch_pa + 0x00, cmd_null);	/*  ch_cmd_head  */
	put_be32(env->ram + ch_pa + 0x04, cmd_null);	/*  ch_cmd_tail  */
	put_be32(env->ram + ch_pa + 0x08, sts_null);	/*  ch_status_head  */
	put_be32(env->ram + ch_pa + 0x0c, sts_null);	/*  ch_status_tail  */
	env->ram[ch_pa + 0x10] = ipl;
	env->ram[ch_pa + 0x11] = ivec;
	env->ram[ch_pa + 0x12] = prio;

	csr_w32(d, MVME327_CSR_ADDR, ch_pa);
	csr_w8(d, MVME327_CSR_ADDR_MOD, 0x0d);
	csr_w8(d, MVME327_CSR_DATA_WIDTH, 32);
	csr_w16(d, MVME327_CSR_TAS,
	    MVME327_TAS_TAS | MVME327_TAS_VALID_COMMAND |
	    MVME327_CMD_CHANNEL_CREATE);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);

	CHECK((csr_r16(d, MVME327_CSR_TAS) & MVME327_TAS_VALID_STATUS) != 0);
	status = csr_r8(d, MVME327_CSR_STATUS);

	/*  Acknowledge command completion:  */
	csr_w16(d, MVME327_CSR_TAS,
	    csr_r16(d, MVME327_CSR_TAS) | MVME327_TAS_COMMAND_COMPLETE);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);
	CHECK_EQ(csr_r16(d, MVME327_CSR_TAS), 0);
	return status;
}

static void test_csr_reset_and_id(void)
{
	struct mock_mvme327_env env;
	struct mvme327_data *d = make_dev(&env);

	/*  Host SCSI ID at 0xff:  */
	CHECK_EQ(csr_r8(d, MVME327_CSR_ID), MVME327_DEFAULT_HOST_ID);
	/*  Out-of-range CSR access returns 0:  */
	{
		uint8_t v = 0;
		CHECK_EQ(dev_mvme327_csr_access(NULL, NULL, MVME327_CSR_SIZE,
		    &v, 1, MEM_READ, d), 0);
	}

	/*  BE 32/16/8-bit register access:  */
	csr_w32(d, MVME327_CSR_ADDR, 0x12345678U);
	CHECK_EQ(csr_r32(d, MVME327_CSR_ADDR), 0x12345678U);
	CHECK_EQ(csr_r16(d, MVME327_CSR_ADDR), 0x1234U);
	CHECK_EQ(csr_r8(d, MVME327_CSR_ADDR + 3), 0x78U);

	/*  Asserting CSR_RESET sets CSR_BUSY and clears CSR_ADDR:  */
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_RESET);
	CHECK_EQ(csr_r16(d, MVME327_CSR_CONTROL) &
	    (MVME327_CSR_RESET | MVME327_CSR_BUSY),
	    MVME327_CSR_RESET | MVME327_CSR_BUSY);
	CHECK_EQ(csr_r32(d, MVME327_CSR_ADDR), 0);

	/*  Releasing CSR_RESET clears both RESET and BUSY:  */
	csr_w16(d, MVME327_CSR_CONTROL, 0);
	CHECK_EQ(csr_r16(d, MVME327_CSR_CONTROL) &
	    (MVME327_CSR_RESET | MVME327_CSR_BUSY), 0);

	dev_mvme327_destroy(d);
}

static void test_channel_lifecycle(void)
{
	struct mock_mvme327_env env;
	struct mvme327_data *d = make_dev(&env);
	int i;

	/*  Create 16 channels (the max), verify ch_num and ch_valid:  */
	for (i = 0; i < 16; i++) {
		uint32_t pa = 0x1000 + (uint32_t) i * 0x100;
		CHECK_EQ(create_channel(d, &env, pa, pa + 0x40, pa + 0x60,
		    2, (uint8_t) (0x60 + i), 0), MVME327_STATUS_OK);
		CHECK_EQ(env.ram[pa + 0x14], (uint8_t) i);
		CHECK_EQ(env.ram[pa + 0x15], 1);
	}

	/*  17th channel fails with STATUS_NO_MORE_CH:  */
	CHECK_EQ(create_channel(d, &env, 0x2000, 0x2040, 0x2060, 2, 0x70, 0),
	    MVME327_STATUS_NO_MORE_CH);

	/*  Delete channel 0, verify ch_valid cleared:  */
	csr_w32(d, MVME327_CSR_ADDR, 0x1000);
	csr_w16(d, MVME327_CSR_TAS,
	    MVME327_TAS_TAS | MVME327_TAS_VALID_COMMAND |
	    MVME327_CMD_CHANNEL_DELETE);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);
	CHECK_EQ(csr_r8(d, MVME327_CSR_STATUS), MVME327_STATUS_OK);
	CHECK_EQ(env.ram[0x1015], 0);
	csr_w16(d, MVME327_CSR_TAS,
	    csr_r16(d, MVME327_CSR_TAS) | MVME327_TAS_COMMAND_COMPLETE);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);

	/*  Deleting again returns STATUS_NO_SUCH_CH:  */
	csr_w32(d, MVME327_CSR_ADDR, 0x1000);
	csr_w16(d, MVME327_CSR_TAS,
	    MVME327_TAS_TAS | MVME327_TAS_VALID_COMMAND |
	    MVME327_CMD_CHANNEL_DELETE);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);
	CHECK_EQ(csr_r8(d, MVME327_CSR_STATUS), MVME327_STATUS_NO_SUCH_CH);
	csr_w16(d, MVME327_CSR_TAS,
	    csr_r16(d, MVME327_CSR_TAS) | MVME327_TAS_COMMAND_COMPLETE);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);

	/*  Invalid CSR TAS command returns STATUS_INVALID_CMD:  */
	csr_w16(d, MVME327_CSR_TAS,
	    MVME327_TAS_TAS | MVME327_TAS_VALID_COMMAND | 0x00ff);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);
	CHECK_EQ(csr_r8(d, MVME327_CSR_STATUS), MVME327_STATUS_INVALID_CMD);

	dev_mvme327_destroy(d);
}

static void test_envelope_pipe_and_inquiry(void)
{
	struct mock_mvme327_env env;
	struct mvme327_data *d = make_dev(&env);
	uint32_t ch_pa = 0x1000;
	uint32_t env0 = 0x1100, env1 = 0x1110, env2 = 0x1120;
	uint32_t pkt0 = 0x1200, pkt1 = 0x1240;
	uint32_t inq_buf = 0x2000;

	CHECK_EQ(create_channel(d, &env, ch_pa, env0, env1, 2, 0x64, 0),
	    MVME327_STATUS_OK);

	/*  Queue 2 packets back-to-back on the command pipe:
	    env0 -> env2 (new cmd NULL), with pkt0 = INQUIRY target 0 lun 0.  */
	memset(env.ram + pkt0, 0, 48);
	env.ram[pkt0 + 0x00] = MVME327_PKT_INQUIRY;
	env.ram[pkt0 + 0x02] = MVME327_DEV_SCSI;
	env.ram[pkt0 + 0x03] = 0x00;		/*  target 0, lun 0  */
	put_be32(env.ram + pkt0 + 0x0c, inq_buf);
	put_be16(env.ram + pkt0 + 0x1a, 36);

	/*  env0 -> env2 -> env_null(0x1130), pkt1 = INQUIRY missing target 5  */
	memset(env.ram + pkt1, 0, 48);
	env.ram[pkt1 + 0x00] = MVME327_PKT_INQUIRY;
	env.ram[pkt1 + 0x02] = MVME327_DEV_SCSI;
	env.ram[pkt1 + 0x03] = 0x50;		/*  target 5, lun 0  */
	put_be32(env.ram + pkt1 + 0x0c, inq_buf + 0x100);
	put_be16(env.ram + pkt1 + 0x1a, 36);

	put_be32(env.ram + env0 + 0x00, env2);
	put_be32(env.ram + env0 + 0x04, pkt0);
	env.ram[env0 + 0x08] = 1;

	put_be32(env.ram + env2 + 0x00, 0x1130);
	put_be32(env.ram + env2 + 0x04, pkt1);
	env.ram[env2 + 0x08] = 1;
	memset(env.ram + 0x1130, 0, 12);	/*  NULL sentinel  */

	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);

	/*  Verify envelope conservation and pointers:
	    cmd_head == 0x1130, status_tail == env2 (invalid NULL sentinel),
	    env1 -> env0 (pkt0, valid=1), env0 -> env2 (pkt1, valid=1).  */
	CHECK_EQ(get_be32(env.ram + ch_pa + 0x00), 0x1130U);
	CHECK_EQ(get_be32(env.ram + ch_pa + 0x0c), env2);
	CHECK_EQ(env.ram[env1 + 0x08], 1);
	CHECK_EQ(get_be32(env.ram + env1 + 0x00), env0);
	CHECK_EQ(get_be32(env.ram + env1 + 0x04), pkt0);
	CHECK_EQ(env.ram[env0 + 0x08], 1);
	CHECK_EQ(get_be32(env.ram + env0 + 0x00), env2);
	CHECK_EQ(get_be32(env.ram + env0 + 0x04), pkt1);
	CHECK_EQ(env.ram[env2 + 0x08], 0);

	/*  Verify INQUIRY results:  */
	CHECK_EQ(env.ram[pkt0 + 0x1c], MVME327_ERR_OK);
	CHECK_EQ(get_be16(env.ram + pkt0 + 0x28), 36);
	CHECK(memcmp(env.ram + inq_buf + 8, "TEST    MVME327 ", 16) == 0);
	CHECK_EQ(env.ram[pkt1 + 0x1c], MVME327_ERR_SELECT_TIMEOUT);

	/*  Verify 2 queued VME IRQs at level 2 with vector 0x64:  */
	CHECK_EQ(env.irq_asserted[2], 1);
	CHECK_EQ(dev_mvme327_vme_iack(d, 3), -1);
	CHECK_EQ(dev_mvme327_vme_iack(d, 2), 0x64);
	CHECK_EQ(env.irq_asserted[2], 1);	/*  1 still queued  */
	CHECK_EQ(dev_mvme327_vme_iack(d, 2), 0x64);
	CHECK_EQ(env.irq_asserted[2], 0);	/*  queue empty -> deasserted  */
	CHECK_EQ(dev_mvme327_vme_iack(d, 2), -1);

	dev_mvme327_destroy(d);
}

static void test_scsi_flat_and_sg_dma(void)
{
	struct mock_mvme327_env env;
	struct mvme327_data *d = make_dev(&env);
	uint32_t ch_pa = 0x1000;
	uint32_t cmd_e = 0x1100, sts_e = 0x1110, next_e = 0x1120;
	uint32_t pkt_pa = 0x1200, scsi_pa = 0x1300;
	uint32_t sg_pa = 0x1400;
	uint32_t buf_a = 0x2000, buf_b = 0x2100;
	size_t i;

	CHECK_EQ(create_channel(d, &env, ch_pa, cmd_e, sts_e, 0, 0, 0),
	    MVME327_STATUS_OK);

	/*  1. Scatter/gather READ (2 segments of 8 bytes each = 16 bytes):  */
	env.next_status = 0x00;
	env.next_msg_in = 0x00;
	put_be32(env.ram + sg_pa + 0, buf_a);
	put_be32(env.ram + sg_pa + 4, 8);
	put_be32(env.ram + sg_pa + 8, buf_b);
	put_be32(env.ram + sg_pa + 12, 8);

	memset(env.ram + scsi_pa, 0, 64);
	put_be16(env.ram + scsi_pa + 0x04, MVME327_SCSI_CTRL_SG);
	env.ram[scsi_pa + 0x06] = 6;
	env.ram[scsi_pa + 0x08] = SCSICMD_READ;
	put_be32(env.ram + scsi_pa + 0x14, 16);
	put_be32(env.ram + scsi_pa + 0x18, sg_pa);

	memset(env.ram + pkt_pa, 0, 48);
	env.ram[pkt_pa + 0x00] = MVME327_PKT_SCSI;
	env.ram[pkt_pa + 0x02] = MVME327_DEV_SCSI;
	env.ram[pkt_pa + 0x03] = 0x00;		/*  target 0, lun 0  */
	put_be32(env.ram + pkt_pa + 0x08, scsi_pa);
	put_be16(env.ram + pkt_pa + 0x14, 2);	/*  sg_count = 2  */

	put_be32(env.ram + cmd_e + 0x00, next_e);
	put_be32(env.ram + cmd_e + 0x04, pkt_pa);
	env.ram[cmd_e + 0x08] = 1;
	memset(env.ram + next_e, 0, 12);

	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);

	CHECK_EQ(env.ram[pkt_pa + 0x1c], MVME327_ERR_OK);
	CHECK_EQ(get_be16(env.ram + pkt_pa + 0x28), 16);
	CHECK_EQ(env.ram[scsi_pa + 0x1c], 0x00);
	for (i = 0; i < 8; i++) {
		CHECK_EQ(env.ram[buf_a + i], (uint8_t) (0xa0 + i));
		CHECK_EQ(env.ram[buf_b + i], (uint8_t) (0xa8 + i));
	}

	/*  2. Scatter/gather WRITE (DATA_OUT, 2 segments of 8 bytes each):  */
	for (i = 0; i < 8; i++) {
		env.ram[buf_a + i] = (uint8_t) (0x30 + i);
		env.ram[buf_b + i] = (uint8_t) (0x38 + i);
	}
	env.next_status = 0x02;		/*  test status propagation  */
	env.ram[scsi_pa + 0x08] = SCSICMD_WRITE;

	put_be32(env.ram + next_e + 0x00, sts_e);	/*  reuse old status env  */
	put_be32(env.ram + next_e + 0x04, pkt_pa);
	env.ram[next_e + 0x08] = 1;
	memset(env.ram + sts_e, 0, 12);

	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);

	CHECK_EQ(env.ram[pkt_pa + 0x1c], MVME327_ERR_OK);
	CHECK_EQ(env.ram[scsi_pa + 0x1c], 0x02);
	CHECK_EQ(env.written_len, 16);
	for (i = 0; i < 16; i++)
		CHECK_EQ(env.written_data[i], (uint8_t) (0x30 + i));

	/*  3. Non-zero LUN via CMD_SCSI: INQUIRY returns 0x7f, READ returns CHECK CONDITION:  */
	memset(env.ram + scsi_pa, 0, 64);
	env.ram[scsi_pa + 0x06] = 6;
	env.ram[scsi_pa + 0x08] = SCSICMD_INQUIRY;
	put_be32(env.ram + scsi_pa + 0x14, 36);
	put_be32(env.ram + scsi_pa + 0x18, buf_a);
	env.ram[pkt_pa + 0x03] = 0x01;		/*  target 0, lun 1  */

	put_be32(env.ram + sts_e + 0x00, cmd_e);
	put_be32(env.ram + sts_e + 0x04, pkt_pa);
	env.ram[sts_e + 0x08] = 1;
	memset(env.ram + cmd_e, 0, 12);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);

	CHECK_EQ(env.ram[pkt_pa + 0x1c], MVME327_ERR_OK);
	CHECK_EQ(env.ram[scsi_pa + 0x1c], 0x00);
	CHECK_EQ(env.ram[buf_a], 0x7f);

	env.ram[scsi_pa + 0x08] = SCSICMD_READ;
	put_be32(env.ram + cmd_e + 0x00, next_e);
	put_be32(env.ram + cmd_e + 0x04, pkt_pa);
	env.ram[cmd_e + 0x08] = 1;
	memset(env.ram + next_e, 0, 12);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);

	CHECK_EQ(env.ram[pkt_pa + 0x1c], MVME327_ERR_OK);
	CHECK_EQ(env.ram[scsi_pa + 0x1c], 0x02);	/*  CHECK CONDITION  */

	dev_mvme327_destroy(d);
}

static void test_channel_priority_and_reset_clears_irqs(void)
{
	struct mock_mvme327_env env;
	struct mvme327_data *d = make_dev(&env);

	/*  Channel 0: lower priority (prio=5), target 0, IPL 2 vec 0x50.
	    Channel 1: higher priority (prio=1), target 2, IPL 4 vec 0x51.  */
	CHECK_EQ(create_channel(d, &env, 0x1000, 0x1100, 0x1110, 2, 0x50, 5),
	    MVME327_STATUS_OK);
	CHECK_EQ(create_channel(d, &env, 0x1400, 0x1500, 0x1510, 4, 0x51, 1),
	    MVME327_STATUS_OK);

	/*  Queue INQUIRY on channel 0 (target 0) and channel 1 (target 2):  */
	env.ram[0x1200 + 0x00] = MVME327_PKT_INQUIRY;
	env.ram[0x1200 + 0x02] = MVME327_DEV_SCSI;
	env.ram[0x1200 + 0x03] = 0x00;
	put_be32(env.ram + 0x1200 + 0x0c, 0x2000);
	put_be16(env.ram + 0x1200 + 0x1a, 36);
	put_be32(env.ram + 0x1100 + 0x00, 0x1120);
	put_be32(env.ram + 0x1100 + 0x04, 0x1200);
	env.ram[0x1100 + 0x08] = 1;

	env.ram[0x1600 + 0x00] = MVME327_PKT_INQUIRY;
	env.ram[0x1600 + 0x02] = MVME327_DEV_SCSI;
	env.ram[0x1600 + 0x03] = 0x20;
	put_be32(env.ram + 0x1600 + 0x0c, 0x2100);
	put_be16(env.ram + 0x1600 + 0x1a, 36);
	put_be32(env.ram + 0x1500 + 0x00, 0x1520);
	put_be32(env.ram + 0x1500 + 0x04, 0x1600);
	env.ram[0x1500 + 0x08] = 1;

	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);

	/*  Channel 1 (priority 1, target 2) must drain before channel 0 (priority 5, target 0):  */
	CHECK_EQ(env.exec_order_len, 2);
	CHECK_EQ(env.exec_order[0], 2);
	CHECK_EQ(env.exec_order[1], 0);
	CHECK_EQ(env.irq_asserted[2], 1);
	CHECK_EQ(env.irq_asserted[4], 1);

	/*  Reset must deassert all pending VME IRQs:  */
	dev_mvme327_reset(d);
	CHECK_EQ(env.irq_asserted[2], 0);
	CHECK_EQ(env.irq_asserted[4], 0);
	CHECK_EQ(dev_mvme327_vme_iack(d, 2), -1);
	CHECK_EQ(dev_mvme327_vme_iack(d, 4), -1);

	dev_mvme327_destroy(d);
}

static void test_bpp_high_level_config_and_rw(void)
{
	struct mock_mvme327_env env;
	struct mvme327_data *d = make_dev(&env);
	uint32_t ch_pa = 0x1000;
	uint32_t sts_e = 0x1100;
	uint32_t e0 = 0x1110, e1 = 0x1120, e2 = 0x1130, e3 = 0x1140, e4 = 0x1150;
	uint32_t pkt_pa = 0x1200, buf_pa = 0x2000;

	CHECK_EQ(create_channel(d, &env, ch_pa, e0, sts_e, 0, 0, 0),
	    MVME327_STATUS_OK);

	/*  1. MVME327_PKT_GET_CONFIG (0x03) fills 36-byte disk geometry:  */
	memset(env.ram + pkt_pa, 0, 48);
	env.ram[pkt_pa + 0x00] = MVME327_PKT_GET_CONFIG;
	env.ram[pkt_pa + 0x02] = MVME327_DEV_SCSI;
	env.ram[pkt_pa + 0x03] = 0x00;
	put_be32(env.ram + pkt_pa + 0x0c, buf_pa);
	put_be32(env.ram + e0 + 0x00, e1);
	put_be32(env.ram + e0 + 0x04, pkt_pa);
	env.ram[e0 + 0x08] = 1;
	memset(env.ram + e1, 0, 12);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);
	CHECK_EQ(env.ram[pkt_pa + 0x1c], MVME327_ERR_OK);
	CHECK_EQ(get_be16(env.ram + buf_pa + 0x08), 512U);

	/*  2. MVME327_PKT_CONFIG (0x04) succeeds on existing target:  */
	memset(env.ram + pkt_pa, 0, 48);
	env.ram[pkt_pa + 0x00] = MVME327_PKT_CONFIG;
	env.ram[pkt_pa + 0x02] = MVME327_DEV_SCSI;
	env.ram[pkt_pa + 0x03] = 0x00;
	put_be32(env.ram + e1 + 0x00, e2);
	put_be32(env.ram + e1 + 0x04, pkt_pa);
	env.ram[e1 + 0x08] = 1;
	memset(env.ram + e2, 0, 12);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);
	CHECK_EQ(env.ram[pkt_pa + 0x1c], MVME327_ERR_OK);

	/*  3. MVME327_PKT_READ (0x01) reads 1 sector (512 bytes):  */
	memset(env.ram + pkt_pa, 0, 48);
	memset(env.ram + buf_pa, 0, 512);
	env.ram[pkt_pa + 0x00] = MVME327_PKT_READ;
	env.ram[pkt_pa + 0x02] = MVME327_DEV_SCSI;
	env.ram[pkt_pa + 0x03] = 0x00;
	put_be32(env.ram + pkt_pa + 0x08, 0);
	put_be32(env.ram + pkt_pa + 0x0c, buf_pa);
	put_be32(env.ram + pkt_pa + 0x10, 1);
	put_be32(env.ram + e2 + 0x00, e3);
	put_be32(env.ram + e2 + 0x04, pkt_pa);
	env.ram[e2 + 0x08] = 1;
	memset(env.ram + e3, 0, 12);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);
	CHECK_EQ(env.ram[pkt_pa + 0x1c], MVME327_ERR_OK);
	CHECK_EQ(get_be16(env.ram + pkt_pa + 0x28), 512U);
	CHECK_EQ(env.ram[buf_pa + 0], 0xa0);
	CHECK_EQ(env.ram[buf_pa + 511], (uint8_t) (0xa0 + (511 & 0x3f)));

	/*  4. MVME327_PKT_WRITE (0x02) writes 1 sector (512 bytes):  */
	memset(env.ram + pkt_pa, 0, 48);
	env.ram[buf_pa + 0] = 0x5a;
	env.ram[buf_pa + 1] = 0xc3;
	env.ram[pkt_pa + 0x00] = MVME327_PKT_WRITE;
	env.ram[pkt_pa + 0x02] = MVME327_DEV_SCSI;
	env.ram[pkt_pa + 0x03] = 0x00;
	put_be32(env.ram + pkt_pa + 0x08, 2);
	put_be32(env.ram + pkt_pa + 0x0c, buf_pa);
	put_be32(env.ram + pkt_pa + 0x10, 1);
	put_be32(env.ram + e3 + 0x00, e4);
	put_be32(env.ram + e3 + 0x04, pkt_pa);
	env.ram[e3 + 0x08] = 1;
	memset(env.ram + e4, 0, 12);
	csr_w16(d, MVME327_CSR_CONTROL, MVME327_CSR_ATTENTION);
	CHECK_EQ(env.ram[pkt_pa + 0x1c], MVME327_ERR_OK);
	CHECK_EQ(get_be16(env.ram + pkt_pa + 0x28), 512U);
	CHECK_EQ(env.written_data[0], 0x5a);
	CHECK_EQ(env.written_data[1], 0xc3);

	dev_mvme327_destroy(d);
}

int main(void)
{
	test_csr_reset_and_id();
	test_channel_lifecycle();
	test_envelope_pipe_and_inquiry();
	test_scsi_flat_and_sg_dma();
	test_channel_priority_and_reset_clears_irqs();
	test_bpp_high_level_config_and_rw();
	return unit_result();
}
