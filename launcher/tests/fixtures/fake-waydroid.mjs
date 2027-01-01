// Stand-in for the `waydroid` command: answers --version with FAKE_WAYDROID_VERSION.
console.log(process.env.FAKE_WAYDROID_VERSION || '1.6.3');
