// Only the cleaned snapshot produced by the stock wrapper is visible here.
import * as ubus from 'ubus';
import * as uloop from 'uloop';
import * as fs from 'fs';
import * as uci from 'uci';
uloop.init();
let bus = ubus.connect('/run/bus');
if (!bus) die('ubus connect failed');
let object = bus.publish('ufiber', {
    status: {
        args: {},
        call: function(req) {
            let data = json(fs.readfile('/etc/uf-status.json'));
            let cfg = uci.cursor();
            data.board = cfg.get('ufiber', 'board', 'model');
            data.mode = cfg.get('ufiber', 'board', 'mode');
            return data;
        }
    }
});
if (!object) die('ubus publish failed');
uloop.run();
