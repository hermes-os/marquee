// The software scene graph's soft shadows (SoftShadow.qml's Canvas path),
// kept by what they look like. A Canvas `shadowBlur` is a raster convolution
// on the GUI thread, a few hundred milliseconds for one card's shadow, and a
// screen of cards casts the same shadow many times over: Home built 6.6 s of
// them in a single frame. A shadow already painted is copied instead.
.pragma library

// About 1 MB a shadow at most for a card; the oldest goes first.
const limit = 32
const images = new Map()

function key(width, height, reach, radius, blur, offsetY, color) {
    return [width, height, reach, radius, blur, offsetY, color].join("|")
}

function take(name) {
    const image = images.get(name)
    if (image !== undefined) {
        images.delete(name)
        images.set(name, image)
    }
    return image
}

function size() {
    return images.size
}

function keep(name, image) {
    images.set(name, image)
    while (images.size > limit) {
        images.delete(images.keys().next().value)
    }
}
