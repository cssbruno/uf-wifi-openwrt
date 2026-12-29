// Settings kept in flash. Values only go in. A page learns which ones exist
// and shows no value except the VLAN number.
const fs = require('fs');

function state() {
    let x = match(fs.readfile('/tmp/uf-saved') ?? '',
        /^settings=v1 state=(empty|saved|fallback|damaged) generation=(0|[1-9][0-9]{0,9}) serial=([01]) mac=([01]) slid=([01]) login=([01]) vlan=(none|untagged|[1-9][0-9]{0,3})\n$/);
    if (!x || (x[6] == '1') != (x[7] != 'none')) return null;
    return {
        serial: x[3] == '1', mac: x[4] == '1', slid: x[5] == '1',
        login: x[6] == '1', vlan: x[6] == '1' ? x[7] : null
    };
}

// Fixed commands. A refusal is false. An unconfirmed write is null, so
// callers that only test success still stop in either case.
function run(command, text) {
    let out = fs.popen(command, 'w');
    if (!out) return false;
    let sent = length(text) ? out.write(text) : 0;
    let status = out.close();
    if (status === 1) return false;
    return status === 0 && sent === length(text) ? true : null;
}

return {
    state,
    // An empty value erases its field. Fields left out keep their value.
    save: function(fields) {
        let text = '';
        for (let name, value in fields) text += name + '=' + value + '\n';
        return run('/usr/libexec/uf-saved set 2>/dev/null', text);
    },
    erase: () => run('/usr/libexec/uf-saved erase 2>/dev/null', '')
};
