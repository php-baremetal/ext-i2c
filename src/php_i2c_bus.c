/*
   +----------------------------------------------------------------------+
   | php-baremetal: ext-i2c                                               |
   +----------------------------------------------------------------------+
   | Copyright (c) 2026 Gianfrancesco Aurecchia                           |
   +----------------------------------------------------------------------+
   | This source file is subject to the MIT license, that is bundled with |
   | this package in the file LICENSE.                                    |
   +----------------------------------------------------------------------+
   | Authors: Gianfrancesco Aurecchia <gianfri@php-baremetal.com>         |
   +----------------------------------------------------------------------+
*/

/*
 * Baremetal\I2c\Bus: an I2C master bus, keyed by (port, sda, scl). Ownership is SYNC (per-bus lock) or
 * CORE1 (the executor owns the wire).
 */
#include "php_i2c.h"
#include "bm_i2c_hal.h"
#include "zend_exceptions.h"
#include "bm_board.h"
#include "ext/spl/spl_exceptions.h"
#include "event_bus_php.h"   /* bm_events_power_save: CORE1 is rejected under power-save */

zend_class_entry *i2c_bus_ce;
static zend_object_handlers i2c_bus_handlers;

static zend_object *i2c_bus_create(zend_class_entry *ce)
{
    i2c_bus_object *o = zend_object_alloc(sizeof(i2c_bus_object), ce);
    zend_object_std_init(&o->std, ce);
    object_properties_init(&o->std, ce);
    o->std.handlers = &i2c_bus_handlers;
    o->bus = NULL;
    return &o->std;
}

static void i2c_bus_free(zend_object *obj)
{
    zend_object_std_dtor(obj);   /* the registry entry outlives the object */
}

ZEND_BEGIN_ARG_INFO_EX(arginfo_bus_ctor, 0, 0, 2)
    ZEND_ARG_TYPE_INFO(0, sda, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO(0, scl, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, port, IS_LONG, 0, "-1")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, owner, IS_LONG, 0, "0")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_OBJ_INFO_EX(arginfo_bus_onboard, 0, 0, Baremetal\\I2c\\Bus, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, block, IS_STRING, 0, "'i2c'")
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, owner, IS_LONG, 0, "0")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_OBJ_INFO_EX(arginfo_bus_device, 0, 1, Baremetal\\I2c\\Device, 0)
    ZEND_ARG_TYPE_INFO(0, address, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, hz, IS_LONG, 0, "100000")
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_bus_scan, 0, 0, IS_ARRAY, 0)
ZEND_END_ARG_INFO()

/* The one way to open a bus: the constructor and onboard() both end here. Throws and returns false on failure. */
static bool i2c_bus_open(zend_object *obj, zend_long sda, zend_long scl, zend_long port, zend_long owner,
                         uint32_t owner_arg)
{
    if (owner != I2C_OWNER_SYNC && owner != I2C_OWNER_CORE1) {
        zend_argument_value_error(owner_arg, "must be Bus::SYNC or Bus::CORE1");
        return false;
    }

    if (owner == I2C_OWNER_CORE1 && bm_events_power_save()) {
        zend_throw_exception(zend_ce_exception,
            "Bus::CORE1 is not available with the power-save option; use Bus::SYNC", 0);
        return false;
    }

    bm_err_t err = BM_OK;
    i2c_bus_t *bus = i2c_bus_get((int) port, (int) sda, (int) scl, (i2c_owner_t) owner, &err);
    if (!bus) {
        zend_throw_exception_ex(zend_ce_exception, 0,
            "cannot open I2C bus (sda=%d scl=%d): %s", (int) sda, (int) scl, bm_i2c_hal_err_name(err));
        return false;
    }
    i2c_bus_object_from(obj)->bus = bus;
    return true;
}

PHP_METHOD(I2cBus, __construct)
{
    zend_long sda, scl, port = I2C_PORT_AUTO, owner = I2C_OWNER_SYNC;
    ZEND_PARSE_PARAMETERS_START(2, 4)
        Z_PARAM_LONG(sda)
        Z_PARAM_LONG(scl)
        Z_PARAM_OPTIONAL
        Z_PARAM_LONG(port)
        Z_PARAM_LONG(owner)
    ZEND_PARSE_PARAMETERS_END();

    if (!i2c_bus_open(Z_OBJ_P(ZEND_THIS), sda, scl, port, owner, 4)) {
        RETURN_THROWS();
    }
}

PHP_METHOD(I2cBus, onboard)
{
    char *block = "i2c";
    size_t block_len = sizeof("i2c") - 1;
    zend_long owner = I2C_OWNER_SYNC;
    ZEND_PARSE_PARAMETERS_START(0, 2)
        Z_PARAM_OPTIONAL
        Z_PARAM_STRING(block, block_len)
        Z_PARAM_LONG(owner)
    ZEND_PARSE_PARAMETERS_END();

    const char *type = bm_board_type(block);
    if (!type) {
        zend_throw_exception_ex(spl_ce_RuntimeException, 0, "board '%s' has no '%s' block", bm_board_id(), block);
        RETURN_THROWS();
    }
    if (strcmp(type, "i2c") != 0) {
        zend_throw_exception_ex(spl_ce_RuntimeException, 0, "board '%s' has a %s of type '%s', not 'i2c'",
            bm_board_id(), block, type);
        RETURN_THROWS();
    }
    int sda, scl;
    if (!bm_board_int(block, "sda", &sda)) {
        zend_throw_exception_ex(spl_ce_RuntimeException, 0, "board '%s': %s.sda is missing", bm_board_id(), block);
        RETURN_THROWS();
    }
    if (!bm_board_int(block, "scl", &scl)) {
        zend_throw_exception_ex(spl_ce_RuntimeException, 0, "board '%s': %s.scl is missing", bm_board_id(), block);
        RETURN_THROWS();
    }

    object_init_ex(return_value, i2c_bus_ce);
    if (!i2c_bus_open(Z_OBJ_P(return_value), sda, scl, I2C_PORT_AUTO, owner, 2)) {
        zval_ptr_dtor(return_value);
        ZVAL_NULL(return_value);   /* the caller frees an unused result: not the object freed here */
        RETURN_THROWS();
    }
}

PHP_METHOD(I2cBus, device)
{
    zend_long addr, hz = I2C_DEFAULT_HZ;
    ZEND_PARSE_PARAMETERS_START(1, 2)
        Z_PARAM_LONG(addr)
        Z_PARAM_OPTIONAL
        Z_PARAM_LONG(hz)
    ZEND_PARSE_PARAMETERS_END();

    if (!i2c_check_addr_hz(1, addr, 2, hz)) {
        RETURN_THROWS();
    }
    i2c_bus_object *o = i2c_bus_object_from(Z_OBJ_P(ZEND_THIS));
    if (!o->bus) {
        zend_throw_exception(zend_ce_exception, "I2c\\Bus is not initialised", 0);
        RETURN_THROWS();
    }

    bm_err_t err = BM_OK;
    i2c_dev_t *dev = i2c_dev_get(o->bus, (uint16_t) addr, (uint32_t) hz, NULL, &err);
    if (!dev && err == BM_ERR_ADDR_IN_USE) {
        zend_throw_exception_ex(zend_ce_exception, 0,
            "address 0x%02X on this bus is already used by another driver", (unsigned) addr);
        RETURN_THROWS();
    }
    if (!dev) {
        zend_throw_exception_ex(zend_ce_exception, 0,
            "cannot add I2C device 0x%02X: %s", (unsigned) addr, bm_i2c_hal_err_name(err));
        RETURN_THROWS();
    }
    i2c_device_object_wrap(return_value, dev);
}

PHP_METHOD(I2cBus, scan)
{
    ZEND_PARSE_PARAMETERS_NONE();

    i2c_bus_object *o = i2c_bus_object_from(Z_OBJ_P(ZEND_THIS));
    if (!o->bus) {
        zend_throw_exception(zend_ce_exception, "I2c\\Bus is not initialised", 0);
        RETURN_THROWS();
    }

    uint8_t found[16];
    bm_err_t serr = i2c_bus_scan_sweep(o->bus, found);
    if (serr != BM_OK) {
        zend_throw_exception_ex(zend_ce_exception, 0,
            "I2C scan aborted, bus stuck (repeated timeouts on SDA=%d SCL=%d): %s",
            o->bus->sda, o->bus->scl, bm_i2c_hal_err_name(serr));
        RETURN_THROWS();
    }

    array_init(return_value);
    for (uint16_t a = I2C_SCAN_FIRST; a <= I2C_SCAN_LAST; a++) {
        if (!(found[a >> 3] & (1u << (a & 7)))) {
            continue;
        }
        zval info;
        array_init(&info);
        i2c_dev_t *dev = i2c_dev_find(o->bus, a);
        if (dev && dev->driver && dev->driver->name) {
            add_assoc_string(&info, "driver", dev->driver->name);
        } else {
            add_assoc_null(&info, "driver");
        }
        add_index_zval(return_value, a, &info);
    }
}

static const zend_function_entry i2c_bus_methods[] = {
    PHP_ME(I2cBus, __construct, arginfo_bus_ctor,   ZEND_ACC_PUBLIC)
    PHP_ME(I2cBus, onboard,     arginfo_bus_onboard, ZEND_ACC_PUBLIC | ZEND_ACC_STATIC)
    PHP_ME(I2cBus, device,      arginfo_bus_device, ZEND_ACC_PUBLIC)
    PHP_ME(I2cBus, scan,        arginfo_bus_scan,   ZEND_ACC_PUBLIC)
    PHP_FE_END
};

void i2c_bus_class_register(void)
{
    zend_class_entry ce;
    INIT_NS_CLASS_ENTRY(ce, "Baremetal\\I2c", "Bus", i2c_bus_methods);
    i2c_bus_ce = zend_register_internal_class(&ce);
    i2c_bus_ce->create_object = i2c_bus_create;

    zend_declare_class_constant_long(i2c_bus_ce, "SYNC", sizeof("SYNC") - 1, I2C_OWNER_SYNC);
    zend_declare_class_constant_long(i2c_bus_ce, "CORE1", sizeof("CORE1") - 1, I2C_OWNER_CORE1);

    memcpy(&i2c_bus_handlers, zend_get_std_object_handlers(), sizeof(zend_object_handlers));
    i2c_bus_handlers.offset = XtOffsetOf(i2c_bus_object, std);
    i2c_bus_handlers.free_obj = i2c_bus_free;
    i2c_bus_handlers.clone_obj = NULL;   /* a copy would not own the bus: clone throws */
}
