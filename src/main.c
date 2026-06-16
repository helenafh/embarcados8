#include <device.h>
#include <drivers/sensor.h>
#include <kernel.h>
#include <logging/log.h>
#include <sys/printk.h>
#include <zephyr.h>

LOG_MODULE_REGISTER(rt_acq, LOG_LEVEL_INF);

#define ACCEL_NODE DT_INST(0, nxp_fxos8700)
#define ACCEL_DEVICE_LABEL DT_LABEL(ACCEL_NODE)

/*
 * Ajuste estes defines para os ensaios:
 * - SAMPLE_PERIOD_US controla a tentativa de taxa de aquisicao.
 * - ENABLE_FIR compara o sistema sem/com filtro.
 * - USE_ZEPHYR_LOG troca printk por LOG_INF para observar perdas/atrasos.
 */
#ifndef SAMPLE_PERIOD_US
#define SAMPLE_PERIOD_US 10000U
#endif

#ifndef ENABLE_FIR
#define ENABLE_FIR 0
#endif

#ifndef USE_ZEPHYR_LOG
#define USE_ZEPHYR_LOG 0
#endif

#ifndef ACCEL_ODR_HZ
#define ACCEL_ODR_HZ 100U
#endif

#define ACQ_THREAD_STACK_SIZE 2048
#define COMMS_THREAD_STACK_SIZE 2048
#define ACQ_THREAD_PRIORITY 4
#define COMMS_THREAD_PRIORITY 5

#define SAMPLE_QUEUE_LEN 64
#define FIR_TAPS 8
#define STATS_INTERVAL_MS 2000U

struct accel_sample {
	uint32_t seq;
	uint64_t timestamp_us;
	int32_t x_milli_ms2;
	int32_t y_milli_ms2;
	int32_t z_milli_ms2;
	uint8_t filtered;
};

K_MSGQ_DEFINE(sample_queue, sizeof(struct accel_sample), SAMPLE_QUEUE_LEN, 4);
K_SEM_DEFINE(accel_ready_sem, 0, 1);
K_SEM_DEFINE(comms_ready_sem, 0, 1);

static const struct device *accel_dev;
static uint32_t samples_acquired;
static uint32_t samples_sent;
static uint32_t samples_dropped;
static uint64_t first_sample_us;
static uint64_t last_sample_us;

static uint64_t uptime_us(void)
{
	static uint32_t last_cycles;
	static uint64_t high_cycles;
	uint32_t cycles = k_cycle_get_32();

	if (cycles < last_cycles) {
		high_cycles += 1ULL << 32;
	}

	last_cycles = cycles;
	return k_cyc_to_us_floor64(high_cycles | cycles);
}

static int32_t sensor_value_to_milli_ms2(const struct sensor_value *value)
{
	return (value->val1 * 1000) + (value->val2 / 1000);
}

static void apply_fir(struct accel_sample *sample)
{
#if ENABLE_FIR
	static int32_t x_hist[FIR_TAPS];
	static int32_t y_hist[FIR_TAPS];
	static int32_t z_hist[FIR_TAPS];
	static uint8_t pos;
	static uint8_t count;
	int64_t x_sum = 0;
	int64_t y_sum = 0;
	int64_t z_sum = 0;
	uint8_t i;

	x_hist[pos] = sample->x_milli_ms2;
	y_hist[pos] = sample->y_milli_ms2;
	z_hist[pos] = sample->z_milli_ms2;

	pos = (pos + 1) % FIR_TAPS;
	if (count < FIR_TAPS) {
		count++;
	}

	for (i = 0; i < count; i++) {
		x_sum += x_hist[i];
		y_sum += y_hist[i];
		z_sum += z_hist[i];
	}

	sample->x_milli_ms2 = x_sum / count;
	sample->y_milli_ms2 = y_sum / count;
	sample->z_milli_ms2 = z_sum / count;
	sample->filtered = 1;
#else
	sample->filtered = 0;
#endif
}

static void emit_data_line(const struct accel_sample *sample)
{
#if USE_ZEPHYR_LOG
	LOG_INF("DATA,%u,%llu,%d,%d,%d,%u",
		sample->seq,
		sample->timestamp_us,
		sample->x_milli_ms2,
		sample->y_milli_ms2,
		sample->z_milli_ms2,
		sample->filtered);
#else
	printk("DATA,%u,%llu,%d,%d,%d,%u\n",
	       sample->seq,
	       sample->timestamp_us,
	       sample->x_milli_ms2,
	       sample->y_milli_ms2,
	       sample->z_milli_ms2,
	       sample->filtered);
#endif
}

static void emit_stats_line(void)
{
	uint64_t elapsed_us = last_sample_us - first_sample_us;
	uint32_t effective_hz_x100 = 0;

	if ((samples_acquired > 1U) && (elapsed_us > 0U)) {
		effective_hz_x100 = (uint32_t)(((uint64_t)(samples_acquired - 1U) *
						100000000ULL) / elapsed_us);
	}

#if USE_ZEPHYR_LOG
	LOG_INF("STATS,acq=%u,sent=%u,drop=%u,rate_x100=%u",
		samples_acquired, samples_sent, samples_dropped, effective_hz_x100);
#else
	printk("STATS,%u,%u,%u,%u\n",
	       samples_acquired, samples_sent, samples_dropped, effective_hz_x100);
#endif
}

static void acquisition_thread(void *arg1, void *arg2, void *arg3)
{
	uint32_t seq = 0;

	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	k_sem_take(&accel_ready_sem, K_FOREVER);

	while (1) {
		struct sensor_value accel[3];
		struct accel_sample sample;
		int err;

		err = sensor_sample_fetch(accel_dev);
		if (err == 0) {
			err = sensor_channel_get(accel_dev, SENSOR_CHAN_ACCEL_XYZ, accel);
		}

		if (err == 0) {
			sample.seq = seq++;
			sample.timestamp_us = uptime_us();
			sample.x_milli_ms2 = sensor_value_to_milli_ms2(&accel[0]);
			sample.y_milli_ms2 = sensor_value_to_milli_ms2(&accel[1]);
			sample.z_milli_ms2 = sensor_value_to_milli_ms2(&accel[2]);

			apply_fir(&sample);

			if (first_sample_us == 0U) {
				first_sample_us = sample.timestamp_us;
			}
			last_sample_us = sample.timestamp_us;
			samples_acquired++;

			if (k_msgq_put(&sample_queue, &sample, K_NO_WAIT) != 0) {
				samples_dropped++;
			}
		} else {
			printk("ERR,accelerometer_read,%d\n", err);
		}

		if (SAMPLE_PERIOD_US > 0U) {
			k_usleep(SAMPLE_PERIOD_US);
		} else {
			k_yield();
		}
	}
}

static void comms_thread(void *arg1, void *arg2, void *arg3)
{
	int64_t last_stats_ms = k_uptime_get();

	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	k_sem_take(&comms_ready_sem, K_FOREVER);

	while (1) {
		struct accel_sample sample;

		if (k_msgq_get(&sample_queue, &sample, K_MSEC(100)) == 0) {
			emit_data_line(&sample);
			samples_sent++;
		}

		if ((k_uptime_get() - last_stats_ms) >= STATS_INTERVAL_MS) {
			emit_stats_line();
			last_stats_ms = k_uptime_get();
		}
	}
}

K_THREAD_DEFINE(acquisition_thread_id, ACQ_THREAD_STACK_SIZE, acquisition_thread,
		NULL, NULL, NULL, ACQ_THREAD_PRIORITY, 0, 0);

K_THREAD_DEFINE(comms_thread_id, COMMS_THREAD_STACK_SIZE, comms_thread,
		NULL, NULL, NULL, COMMS_THREAD_PRIORITY, 0, 0);

void main(void)
{
	struct sensor_value odr;
	int err;

	BUILD_ASSERT(DT_NODE_HAS_STATUS(ACCEL_NODE, okay),
		     "No enabled FXOS8700/MMA8451Q node found in devicetree");

	printk("RT acquisition: period_us=%u, target_hz=%u, fir=%u, zephyr_log=%u\n",
	       SAMPLE_PERIOD_US,
	       SAMPLE_PERIOD_US == 0U ? 0U : (1000000U / SAMPLE_PERIOD_US),
	       ENABLE_FIR,
	       USE_ZEPHYR_LOG);

	accel_dev = DEVICE_DT_GET(ACCEL_NODE);
	printk("ACCEL,devicetree_label,%s\n", ACCEL_DEVICE_LABEL);

	if (!device_is_ready(accel_dev)) {
		printk("ERR,accelerometer_not_ready,%s\n", ACCEL_DEVICE_LABEL);
		return;
	}

	odr.val1 = ACCEL_ODR_HZ;
	odr.val2 = 0;
	err = sensor_attr_set(accel_dev, SENSOR_CHAN_ACCEL_XYZ,
			      SENSOR_ATTR_SAMPLING_FREQUENCY, &odr);
	if (err != 0) {
		printk("WARN,odr_not_configured,%d\n", err);
	}

	printk("CSV: DATA,seq,timestamp_us,x_milli_ms2,y_milli_ms2,z_milli_ms2,filtered\n");
	printk("CSV: STATS,acquired,sent,dropped,effective_hz_x100\n");

	k_sem_give(&comms_ready_sem);
	k_sem_give(&accel_ready_sem);
}
